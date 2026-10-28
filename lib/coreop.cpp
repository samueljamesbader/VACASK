#include <iomanip>
#include <cmath>
#include <filesystem>
#include "coreop.h"
#include "simulator.h"
#include "hmtpgmin.h"
#include "hmtpsrc.h"
#include "common.h"

namespace NAMESPACE {

Id OperatingPointCore::solutionTag = Id::createStatic("op");

// Default parameters
OperatingPointParameters::OperatingPointParameters() {
}

// Introspection for parameters structure
template<> int Introspection<OperatingPointParameters>::setup() {
    registerMember(nodeset);
    registerMember(store); 
    registerMember(write); 
    registerMember(solver); 
    return 0;
}
instantiateIntrospection(OperatingPointParameters);


OperatingPointCore::OperatingPointCore(
    OutputDescriptorResolver& parentResolver, OperatingPointParameters& params, Circuit& circuit, 
    CommonData& commons, 
    CSCRealMatrix& jacobian, VectorRepository<double>& solution, VectorRepository<double>& states, 
    DelayLines& delayLines, DelayMatrixBindings<double*>& delayBindings
) : AnalysisCore(parentResolver, circuit, commons), params(params), outfile(nullptr),
      jac(jacobian), solution(solution), states(states), delayLines_(delayLines), delayBindings_(delayBindings),
      resolver_(circuit),
      nrSolver(circuit, commons, jacobian, states, solution, &delayLines_, &delayBindings_, nrSettings),
      converged_(false), continueState(nullptr), nodesetsMasterSwitch(true) {
    // Error messages name the offending node via the circuit's unknown->name map.
    // The matrix only borrows the resolver; this core owns it.
    jac.setResolver(&resolver_);
}

OperatingPointCore::~OperatingPointCore() {
    outfile.reset();
}

bool OperatingPointCore::resolveOutputDescriptors(bool strict, ErrorConsumer& errors) {
    // Clear output sources
    outputSources.clear();
    // Resolve output descriptors
    bool ok = true;
    for (auto it = outputDescriptors.cbegin(); it != outputDescriptors.cend(); ++it) {
        Node *node;
        Instance *inst;
        switch (it->type) {
        case OutdSolComponent:
            ok = addRealVarOutputSource(strict, it->id, solution, it->id, errors);
            break;
        case OutdOutvar:
            ok = addOutvarOutputSource(strict, it->idId.id1, it->idId.id2, it->name, errors);
            break;
        default:
            // Delegate to parent
            ok = parentResolver.resolveOutputDescriptor(*it, outputSources, strict, errors);
            break;
        }
        if (!ok) {
            break;
        }
    }
    return ok;
}

bool OperatingPointCore::addDefaultOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (savesCount==0) {
        return addAllUnknowns(PTSave("default", Id(), Id()), errors);
    }
    return true;
}

bool OperatingPointCore::initializeOutputs(const std::string& name, ErrorConsumer& errors) {
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    // Create output file if not created yet
    if (!outfile) {
        outfile = std::make_unique<OutputRawfile>(
            name, outputSources,
            (circuit.simulatorOptions().core().rawfile==SimulatorOptions::rawfileBinary ? OutputRawfile::Flags::Binary : OutputRawfile::Flags::None) |
                OutputRawfile::Flags::Padded);
        outfile->setTitle(circuit.title());
        outfile->setPlotname("Operating Point");
    }
    if (!outfile->prologue(errors)) {
        return false;
    }

    return true;
}

bool OperatingPointCore::finalizeOutputs(ErrorConsumer& errors) {
    bool ok = true;
    if (outfile) {
        ok = outfile->epilogue(errors);
        outfile.reset();
    }

    // Write DC solution to repository if analysis is OK
    if (converged_ && params.store.length()>0) {
        auto& sol = circuit.newStoredSolution(params.store);
        sol.setTypeTag(solutionTag);
        sol.setNames(circuit);
        sol.setValues(solution.vector());
        // Do not store states
    }

    return ok;
}

bool OperatingPointCore::deleteOutputs(Id name, ErrorConsumer& errors) {
    // Close output file (if open), Windows cannot delete an open file
    outfile.reset();

    if (!params.write || Simulator::noOutput()) {
        return true;
    }

    // Cannot assume outfile is available
    auto fname = std::string(name)+".raw";
    std::error_code ec;
    std::filesystem::remove(fname, ec);
    return true;
}

bool OperatingPointCore::storeState(size_t ndx, bool storeDetails) {
    auto& repo = coreStates.at(ndx);
    repo.solution.setTypeTag(solutionTag);
    if (storeDetails) {
        repo.solution.setNames(circuit);
    } else {
        repo.solution.clearNames();
    }
    repo.solution.setValues(solution.vector());
    repo.solution.setAuxRealVector(states.vector());
    // Stored state is coherent and valid
    repo.coherent = true;
    repo.valid = true;
    return true;
}

bool OperatingPointCore::restoreState(size_t ndx) {
    // States are op states for sure, no need to check
    auto& state = coreStates.at(ndx);
    if (state.valid) {
        // State is valid
        continueState = &state;
        return true;
    } else { 
        // Nothing to restore, do not use continuation mode
        return false;
    }
}

std::tuple<bool, bool> OperatingPointCore::preMapping(ErrorConsumer& errors) {
    // Go through nodesets. Decode, set, and check delta part.
    // No need to check unknowns part because diagonal entries are
    // always allocated by Circuit.
    auto& nsParam = params.nodeset;
    if (!params.solve && nsParam.type()!=Value::Type::String) {
        // Evaluating at a stored solution requires its name
        errors.push(OpSolveNodesetType{});
        return std::make_tuple(false, false);
    }
    if (nsParam.type()==Value::Type::String) {
        // It is a string.
        // Will retrieve DC solution and set it as nodeset.
        // Nothing to do here because DC solutions do not introduce delta foces.
        return std::make_tuple(true, false);
    } else if (nsParam.type()==Value::Type::ValueVec) {
        // It is a list
        // Retrieve it and check if we need extra matrix entries
        auto& valVec = nsParam.val<ValueVector>();
        auto [ok, needsMapping] = preprocessedNodeset.set(circuit, valVec, errors);
        if (!ok) {
            errors.push(OpNodesetPreprocessFailed{});
        }
        return std::make_tuple(ok, needsMapping);
    } else {
        // Unsupported type, signal an error.
        errors.push(OpNodesetType{});
        return std::make_tuple(false, false);
    }
}

bool OperatingPointCore::populateStructures(ErrorConsumer& errors) {
    // Go through node pairs and add entries to sparsity map
    for(auto& pair : preprocessedNodeset.nodePairs) {
        auto [node1, node2] = pair;
        if (!node1 || !node2) {
            // One of the two nodes was not found, ignore pair
            continue;
        }

        // Forcing entries are resistive
        // We need status to collect the error messages from a function that
        // primarily faces the user and communicates through Status. 
        // We wrap the error message in an error class. 
        Status s;
        if (auto [_, ok] = circuit.createJacobianEntry(node1, node2, EntryFlags::Resistive, s); !ok) {
            errors.push(OpNodesetEntryError{s.message()});
            return false;
        }

        if (auto [_, ok] = circuit.createJacobianEntry(node2, node1, EntryFlags::Resistive, s); !ok) {
            errors.push(OpNodesetEntryError{s.message()});
            return false;
        }
    }

    return true;
}


bool OperatingPointCore::rebuild(ErrorConsumer& errors) {
    auto& options = circuit.simulatorOptions().core();

    // Size delay line information
    delayLines_.scale(circuit.delayHistoryCount());

    // Bind Jacobian entries, bind delay line inputs and outputs
    // Resistive parts bound to entries of jac, reactive parts not bound
    if (!circuit.bind(&jac, Component::Real, std::nullopt, nullptr, Component::Real, std::nullopt, &delayLines_, errors)) {
        return false;
    }

    // Bind to delay line matrix entries
    if (!delayLines_.bindToMatrix(jac, std::nullopt, delayBindings_, errors)) {
        return false;
    }

    // Prepare NR solver settings
    nrSettings = NRSettings {
        .debug = options.nr_debug, 
        .itlim = options.op_itl, 
        .itlimCont = options.op_itlcont, 
        .convIter = options.nr_conviter, 
        .residualCheck = bool(options.nr_residualcheck),  
        .dampingFactor = options.nr_damping, 
        .matrixCheck = bool(options.matrixcheck), 
        .rhsCheck = bool(options.rhscheck), 
        .solutionCheck = bool(options.solutioncheck)
    };
    nrSolver.setForcesFactor(0, options.nr_nsforce);
    nrSolver.setForcesFactor(1, options.nr_nsforce);

    // Create Forces from preprocessed nodesets in solver force slot 1. 
    // This has to be done now for forces that include delta forces
    // (e.g. user nodesets and ics) because nrSolver.rebuild() 
    // (which is called before nrSolver.run()) requires 
    // nrSolver.forcesList[].deltaIndices() to be set up. 
    // Setting up is done by nrSolver.forces().set(). 
    // We also handle ordinary nodesets from solution repository. 
    auto strictforce = circuit.simulatorOptions().core().strictforce; 
    if (params.nodeset.type()==Value::Type::String) {
        String& solutionName = params.nodeset.val<String>();
        if (solutionName.length()>0) {
            // Get solution from repository
            auto solPtr = circuit.storedSolution(solutionName);
            if (!solPtr || solPtr->typeTag()!=solutionTag) {
                if (!params.solve) {
                    errors.push(OpNodesetNotFound{});
                    return false;
                }
                // No nodesets
                nrSolver.forces(1).clear();
                Simulator::wrn() << "Warning, solution '"+solutionName+"' not found. No user nodesets applied.\n";
            } else {
                // Nodesets from solution repository
                if (!nrSolver.setForces(1, *solPtr, strictforce, errors)) {
                    // Abort if strictforce is set (setForces has pushed the detail onto the error stack)
                    if (strictforce) {
                        return false;
                    }
                }
            }
        } else {
            if (!params.solve) {
                errors.push(OpNodesetNotFound{});
                return false;
            }
            // No nodesets, clear slot
            nrSolver.forces(1).clear();
        }
    } else if (params.nodeset.type()==Value::Type::ValueVec) {
        // A list with possibly delta forces
        if (!nrSolver.setForces(1, preprocessedNodeset, false, strictforce, errors)) {
            // Abort on error if strictforce is set (setForces has pushed the detail onto the error stack)
            if (strictforce) {
                return false;
            }
        }
    } else {
        // Error
        errors.push(OpNodesetType{});
        return false;
    }

    // Rebuild NR solver structures
    if (!nrSolver.rebuild(circuit.unknownCount(), errors)) {
        errors.push(OpNrRebuildFailed{});
        return false;
    }

    return true;
}

std::tuple<bool, bool, bool, bool> OperatingPointCore::runSolver(bool continuePrevious, ErrorConsumer& errors) {
    // Each solver run starts with an empty error stack
    errors.clear();

    auto& options = circuit.simulatorOptions().core();
    auto strictforce = options.strictforce; 
    // Assume no initial state given, start with standard initial point. 
    // Coherence information is set by an.cpp and homotopy. 
    // They are responsible for detecting topology changes/rebuilds. 
    // Homotopy sweeps parameters that do not cause topology changes/rebuilds. 
    bool runInContinueMode = false;
    // Handle continuation
    if (continuePrevious) {
        // Continue mode
        if (continueState &&
            continueState->valid && continueState->coherent &&
            continueState->solution.typeTag()==solutionTag &&
            continueState->solution.values().size()==circuit.unknownCount()+1 &&
            continueState->solution.auxRealVector().size()==circuit.statesCount() 
        ) {
            // Continue a state
            // State is valid, coherent, and its lengths match those of the solver vectors
            // Restore current state
            solution.vector() = continueState->solution.values();
            states.vector() = continueState->solution.auxRealVector();
            runInContinueMode = true;
            // No forces applied
            nrSolver.enableForces(0, false);
            nrSolver.enableForces(1, false);
            if (options.op_debug>1) {
                Simulator::dbg() << "OP using ordinary continue mode with stored analysis state.\n";
            }
            // Use forced bypass if allowed
            commons.requestForcedBypass = commons.allowContinueStateBypass;
        } else if (
            continueState && continueState->valid && 
            continueState->solution.typeTag()==solutionTag
        ) {
            // Stored analysis state is valid, but not coherent with current circuit, 
            // its lengths may not match those of the solver vectors. 
            // Use forces to continue, but set no initial states vector nor initial solution. 
            // Ignore forces conflicts arising from stored solution. Slot 0 is for sweep continuation and homotopy. 
            // There should be no such conflicts as we are applying forces to nodes only, not node deltas. 
            strictforce = false;
            if (!nrSolver.setForces(0, continueState->solution, strictforce, errors)) {
                if (strictforce) {
                    // Failed, strictforce set
                    return std::make_tuple(false, false, false, false);
                }
            }
            nrSolver.enableForces(0, true);
            // Disable user-specified forces
            nrSolver.enableForces(1, false);
            if (options.op_debug>1) {
                Simulator::dbg() << "OP using forced continue mode with stored analysis state.\n";
            }
            // Forced bypass is not allowed
            commons.requestForcedBypass = false;
        } else {
            // No valid state, continue with whatever is in solution and states vector
            runInContinueMode = true;
            // No forces applied
            nrSolver.enableForces(0, false);
            nrSolver.enableForces(1, false);
            if (options.op_debug>1) {
                Simulator::dbg() << "OP using ordinary continue mode with previous solution.\n";
            }
            // Forced bypass is allowed if set outside
        }
        // Continue state is spent after first use
        continueState = nullptr;
    } else {
        // Continue mode not requested
        // Disable continuation forces in slot 0
        nrSolver.enableForces(0, false);

        // Apply forces specified by user in slot 1
        nrSolver.enableForces(1, nodesetsMasterSwitch); 
        
        if (options.op_debug>1) {
            Simulator::dbg() << "OP using standard initial solution with forced nodesets.\n";
        }
    }

    auto converged = nrSolver.run(runInContinueMode, errors);
    auto abort = nrSolver.checkFlags(OpNRSolver::Flags::Abort);
    auto finish = nrSolver.checkFlags(OpNRSolver::Flags::Finish);
    auto stop = nrSolver.checkFlags(OpNRSolver::Flags::Stop);
    return std::make_tuple(converged, abort, finish, stop);
}

// Called after rebuild()
std::tuple<bool, bool, bool> OperatingPointCore::evaluate(bool atNodeset, ErrorConsumer& errors) {
    // Set time to 0
    nrSolver.evalSetup().time = 0.0;
    nrSolver.evalSetup().dt = 0.0;

    // Initial step gating
    nrSolver.evalSetup().initialStep = initialStep;

    // Make sure repositories are large enough
    auto n = circuit.unknownCount();
    solution.upsize(2, n+1);
    states.upsize(2, circuit.statesCount());

    // If evaluating at nodeset, copy nodeset to solution
    if (atNodeset) {
        // Copy from forces slot 1 to solution vector
        auto& values = nrSolver.forces(1).unknownValue_;
        if (values.size()!=n+1) {
            errors.push(OpNodesetNotFound{});
            return std::make_tuple(false, false, false);
        }
        // Unknowns missing from the stored solution are an error with strictforce, otherwise a warning
        auto& forced = nrSolver.forces(1).unknownForced_;
        for(decltype(n) u=1; u<=n; u++) {
            if (!forced[u]) {
                OpNodesetIncomplete err{circuit.reprNode(u)->name()};
                if (circuit.simulatorOptions().core().strictforce) {
                    errors.push(std::move(err));
                    return std::make_tuple(false, false, false);
                }
                Simulator::wrn() << "Warning, " << err.format() << "\n";
                break;
            }
        }
        solution.vector() = values;
    }

    // Disable forces
    nrSolver.enableForces(0, false);
    nrSolver.enableForces(1, false);

    if (!nrSolver.evaluate(errors)) {
        errors.push(OpEvaluationFailed{});
        return std::make_tuple(
            false, 
            nrSolver.checkFlags(NRSolverFlags::Finish), 
            nrSolver.checkFlags(NRSolverFlags::Stop)
        );
    }

    // Write results at the evaluation point
    if (outfile && params.write) {
        if (!outfile->addPoint(errors)) {
            return std::make_tuple(
                false, 
                nrSolver.checkFlags(NRSolverFlags::Finish), 
                nrSolver.checkFlags(NRSolverFlags::Stop)
            );
        }
    }
    return std::make_tuple(
        true, 
        nrSolver.checkFlags(NRSolverFlags::Finish), 
        nrSolver.checkFlags(NRSolverFlags::Stop)
    );
}

std::tuple<bool, bool> OperatingPointCore::finalEvaluation(ErrorConsumer& errors) {
    // Copy of solver's evaluator setup, evaluate only (no Jacobian, no RHS, nothing loaded)
    auto es = nrSolver.evalSetup();
    es.time = 0.0;
    es.dt = 0.0;
    es.initialStep = false;
    es.finalStep = true;
    es.nodesetEnabled = false;
    es.enableLimiting = false;
    es.initializeLimiting = false;
    es.allowBypass = false;
    es.forceBypass = false;
    es.requestHighPrecision = true;
    es.evaluateResistiveJacobian = false;
    es.evaluateLinearizedResistiveRhsResidual = false;
    if (!circuit.evalAndLoad(commons, &es, nullptr, nullptr, errors)) {
        errors.push(OpFinalEvaluationFailed{});
        return std::make_tuple(false, false);
    }
    return std::make_tuple(true, es.data.requests.abort);
}

Int OperatingPointCore::iterations() const {
    return nrSolver.iterations();
}

Int OperatingPointCore::iterationLimit(bool continuePrevious) const {
    return continuePrevious ? nrSettings.itlimCont : nrSettings.itlim;
}

// System of equations is 
//   g(x) = 0
//   |      
//   nonlinear vector-valued function at new solution
//
// Linearized system
//   g(xold) + G(xold) (xnew - xold) = 0
//   |         |
//   |         resistive Jacobian
//   function value (residual) at xold
//
// xold .. previous NR solution
// xnew .. new NR solution
//
// The system can be solved as 
//   xnew - xold = - inverse(G(xold)) g(xold)
//   xnew = xold - inverse(G(xold)) g(xold)
//
// We load the Jacobian and residuals, and solve
//   G(xold) deltax = g(xold)
// 
// Then we compute new approximate solution as
//   xnew = xold - deltax
// TODO: verify reactive residual and limiting

// Abort is handled and reported here
// Error messages accumulate across
//   - initial operating point
//   - dynamic gmin stepping
//   - dynamic gshunt steppint
//   - spice3 gmin stepping
//   - source stepping
//   - spice3 source stepping
// Each message starts with a nrSolver error message
// Stop waits until homotopy is done, then yields stop. 
// Finish waits until homotopy is done, does one final evaluation, then yields finish. 
CoreCoroutine OperatingPointCore::coroutine(bool continuePrevious, ErrorConsumer& errors) {
    initProgress(1, 0);

    auto& options = circuit.simulatorOptions().core();
    converged_ = false;
    auto debug = options.op_debug;
    bool leave = false;
    bool tried = false;
    bool finish_ = false;
    bool stop_ = false;

    // Set time to 0
    nrSolver.evalSetup().time = 0.0;
    nrSolver.evalSetup().dt = 0.0;

    // Initial step gating based on what is stored in core's flags
    nrSolver.evalSetup().initialStep = initialStep;

    // Make sure repositories are large enough
    auto n = circuit.unknownCount();
    solution.upsize(2, n+1);
    states.upsize(2, circuit.statesCount());
    
    // Initial plain op
    auto skipinitial = options.op_skipinitial;
    if (!skipinitial) {    
        tried = true;
        bool finish, stop;
        std::tie(converged_, leave, finish, stop) = runSolver(continuePrevious, errors);
        finish_ |= finish;
        stop_ |= stop;
        if (!converged_) {
            errors.push(OpInitialFailed{});
        }
        if (debug>0) {
            if (converged_) {
                Simulator::dbg() << "OP core algorithm converged in " << std::to_string(nrSolver.iterations()) << " NR iteration(s).\n";
            } else {
                Simulator::dbg() << "OP core algorithm failed to converge in " << std::to_string(nrSolver.iterations()) << " NR iteration(s).\n";
            }
        }
    }

    // Try homotopy
    Int homotopySteps = 0;
    if (!converged_ && !leave && options.op_homotopy.size()>0) {
        Homotopy* homotopy;
        for(auto it : options.op_homotopy) {
            // Clear errors at each homotopy run start
            if (it==Homotopy::gdev) {
                if (debug>0) {
                    Simulator::dbg() << "Trying gdev stepping.\n";
                }
                homotopy = new GminStepping(circuit, *this, true);
            } else if (it==Homotopy::gshunt) {
                if (debug>0) {
                    Simulator::dbg() << "Trying gshunt stepping.\n";
                }
                homotopy = new GminStepping(circuit, *this, false);
            } else if (it==Homotopy::spice3Gmin) {
                if (debug>0) {
                    Simulator::dbg() << "Trying SPICE3 gmin stepping.\n";
                }
                homotopy = new Spice3GminStepping(circuit, *this);
            } else if (it==Homotopy::src) {
                if (debug>0) {
                    Simulator::dbg() << "Trying source stepping.\n";
                }
                homotopy = new SourceStepping(circuit, *this, options.op_srchomotopy);
            } else if (it==Homotopy::spice3Src) {
                if (debug>0) {
                    Simulator::dbg() << "Trying SPICE3 source stepping.\n";
                }
                homotopy = new Spice3SourceStepping(circuit, *this);
            } else {
                if (debug>0) {
                    Simulator::dbg() << "Unknown homotopy '"+std::string(it)+"'.\n";
                }
                homotopy = nullptr;
            }
            if (!homotopy) {
                continue;
            }
            // Run
            tried = true;
            bool finish, stop;
            std::tie(converged_, leave, finish, stop) = homotopy->run(errors);
            finish_ |= finish;
            stop_ |= stop;
            homotopySteps += homotopy->stepCount();
            if (debug>0) {
                if (converged_) {
                    Simulator::dbg() << "Homotopy converged in " << std::to_string(homotopy->stepCount()) << " step(s).\n";
                } else {
                    Simulator::dbg() << "Homotopy failed to converge in " << std::to_string(homotopy->stepCount()) << " step(s).\n";
                }
            }
            delete homotopy;
            if (leave || converged_) {
                break;
            }
        }
        if (!converged_) {
            errors.push(OpHomotopyFailed{homotopySteps});
        }
    }
    
    if (!leave) {
        // Did not leave early
        if (!tried) {
            // No algorithm tried
            errors.push(OpNoAlgorithm{});
        } else if (converged_) {
            // If we have gated global events and final step in at least one instance, do one final evaluation
            if ((
                    finalStepGate==FinalStepGate::Yes ||
                    (finalStepGate==FinalStepGate::OnFinish && finish_)
                ) &&
                circuit.checkFlags(Circuit::Flags::GatedGlobalEvents) && circuit.checkFlags(Circuit::Flags::FinalStep)
            ) {
                auto [ok, aborted] = finalEvaluation(errors);
                if (!ok || aborted) {
                    converged_ = false;
                }
            }
            // Tried and converged, accept solution in devices
            if (converged_ && acceptSwitch && !circuit.accept()) {
                converged_ = false;
            }
            // Write results
            if (converged_ && outfile && params.write) {
                if (!outfile->addPoint(errors)) {
                    converged_ = false;
                }
            }
        }
    } else {
        // Leaving early, did not converge
        // Add a status message one level higher
        converged_ = false;
    }

    setProgress(1);

    if (converged_) {
        if (finish_) {
            co_yield CoreState::Finished;
        } else if (stop_) {
            co_yield CoreState::Stopped;
        }
    } else {
        co_yield CoreState::Aborted;
    }
}

std::tuple<bool, bool, bool> OperatingPointCore::run(bool continuePrevious, ErrorConsumer& errors) {
    auto c = coroutine(continuePrevious, errors);
    bool ok = true;
    bool finished = false;
    bool stopped = false;
    while (!c.done()) {
        auto state = c.resume();
        if (state==CoreState::Aborted) {
            ok = false;
            break;
        } else if (state==CoreState::Finished) {
            finished = true;
        } else if (state==CoreState::Stopped) {
            stopped = true;
        }
    }
    return std::make_tuple(ok, finished, stopped);
}

void OperatingPointCore::dump(std::ostream& os) const {
    AnalysisCore::dump(os);
    os << "  Solver ";
    if (converged_) {
        os << "converged";
    } else {
        os << "not converged";
    }
    os << ", last NR run completed with " << std::to_string(nrSolver.iterations()) << " iterations";
    os << std::endl;
    os << "  Results: " << "\n";
    auto n = circuit.unknownCount();
    for(decltype(n) i=1; i<=n; i++) {
        auto rn = circuit.reprNode(i);
        os << "    " << rn->name() << " : " << solution.data()[i] << "\n";
    }
}

}


/*
  op analysis
  - start mode
    start with all zero solution
    use nodeset parameter for nodesets
  - continue mode
    ignore nodeset parameter
    - consistent topology
      start with stored solution
    - inconsistent topology
      use nodesets based on stored solution
      start with all zero solution
  tran analysis
  - icmode = uic
    - start mode and continue mode
      ignore nodeset parameter
      use ic parameter to build initial solution vector
  - icmode = op
    - start mode
      start with all zero solution
      use nodesets in first iterations
      use ic in all iterations (force)
    - continue mode
      ignore nodeset parameter
      - consistent topology
        start with stored solution
        use ic in all iterations (force)
      - inconsistent topology
        start with all zero solution
        use nodesets based on stored solution in first iterations 
        use ic in all iterations (force)
*/
