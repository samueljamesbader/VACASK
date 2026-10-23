#include <iomanip>
#include <cmath>
#include <filesystem>
#include "coreac.h"
#include "simulator.h"
#include "coresweep.h"
#include "context.h"
#include "common.h"
#include "densematrix.h"
#include <numbers>

namespace NAMESPACE {

// Default parameters
ACParameters::ACParameters() {
    opParams.write = 0;
}

template<> int Introspection<ACParameters>::setup() {
    registerMember(from);
    registerMember(to);
    registerMember(step);
    registerMember(mode);
    registerMember(points);
    registerMember(values);
    registerMember(write);
    registerMember(solver);
    registerNamedMember(opParams.write, "writeop");
    registerNamedMember(opParams.nodeset, "nodeset");
    registerNamedMember(opParams.store, "store");
    registerNamedMember(opParams.solve, "opsolve");
    registerNamedMember(opParams.solver, "opsolver");
    
    return 0;
}
instantiateIntrospection(ACParameters);


ACCore::ACCore(
    OutputDescriptorResolver& parentResolver, ACParameters& params, OperatingPointCore& opCore, Circuit& circuit, 
    CommonData& commons, 
    CSCRealMatrix& dcJacobian, VectorRepository<double>& dcSolution, VectorRepository<double>& dcStates, 
    CSCComplexMatrix& acMatrix, Vector<Complex>& acSolution, 
    DelayLines& delayLines, DelayMatrixBindings<Complex*>& delayBindings
) : AnalysisCore(parentResolver, circuit, commons), params(params), outfile(nullptr), opCore_(opCore),
    dcSolution(dcSolution), dcStates(dcStates), dcJacobian(dcJacobian),
    acMatrix(acMatrix), acSolution(acSolution), delayLines_(delayLines), delayBindings_(delayBindings),
    resolver_(circuit), cxSolver_(nullptr) {

    // Set analysis type for the initial operating point analysis
    auto& elsSystem = opCore_.solver().evalSetup();
    elsSystem.staticAnalysis = true;
    elsSystem.dcAnalysis = false;
    elsSystem.acAnalysis = true;

    acMatrix.setResolver(&resolver_);
}

ACCore::~ACCore() {
    outfile.reset();
}

bool ACCore::resolveOutputDescriptors(bool strict, ErrorConsumer& errors) {
    // Clear output sources
    outputSources.clear();
    // Resolve output descriptors
    bool ok = true; 
    for (auto it = outputDescriptors.cbegin(); it != outputDescriptors.cend(); ++it) {
        Node *node;
        Instance *inst;
        switch (it->type) {
        case OutdSolComponent:
            ok = addComplexVarOutputSource(strict, it->id, acSolution, 1, 0, it->id, errors);
            break;
        case OutdFrequency:
            outputSources.emplace_back(&frequency, it->name);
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

bool ACCore::addCoreOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (!addOutputDescriptor(OutputDescriptor(OutdFrequency, "frequency"))) {
        errors.push(CoreAddOutputDescriptor{"frequency"});
        return false;
    }
    return true;
}

bool ACCore::addDefaultOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (savesCount==0) {
        return addAllUnknowns(PTSave("default", Id(), Id()), errors);
    }
    return true;
}

bool ACCore::initializeOutputs(const std::string& name, ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    // Create output file if not created yet
    if (!outfile) {
        outfile = std::make_unique<OutputRawfile>(
            name, outputSources,
            (circuit.simulatorOptions().core().rawfile==SimulatorOptions::rawfileBinary ? OutputRawfile::Flags::Binary : OutputRawfile::Flags::None) |
                OutputRawfile::Flags::Padded | OutputRawfile::Flags::Complex);
        outfile->setTitle(circuit.title());
        outfile->setPlotname("AC Small Signal Analysis");
    }
    if (!outfile->prologue(errors)) {
        return false;
    }

    return true;
}

bool ACCore::finalizeOutputs(ErrorConsumer& errors) {
    if (outfile) {
        bool ok = outfile->epilogue(errors);
        outfile.reset();
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool ACCore::deleteOutputs(Id name, ErrorConsumer& errors) {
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
    
bool ACCore::rebuild(ErrorConsumer& errors) {
    // AC analysis matrix
    if (!acMatrix.rebuild(circuit.sparsityMap(), circuit.unknownCount(), errors)) {
        return false;
    }

    // Delay lines: bind this core's complex bindings into acMatrix.
    // The shared DelayLines object is already sized here - it is scaled by
    // OperatingPointCore::rebuild(), which SmallSignal::rebuildCores() always
    // runs before this core's rebuild(). Do not call delayLines_.scale() again.
    if (!delayLines_.bindToMatrix(acMatrix, std::nullopt, delayBindings_, errors)) {
        errors.push(AcDelayBindFailed{});
        return false;
    }

    // Resistive Jacobian entries remain bound to OP Jacobian,
    // reactive parts will be bound to imaginary entries of acMatrix
    if (!circuit.bind(nullptr, Component::Real, std::nullopt, &acMatrix, Component::Imaginary, std::nullopt, nullptr, errors)) {
        errors.push(AcBindFailed{});
        return false;
    }

    return true;
}

// System of equations is 
//   (G(x) + i C(x)) dx = dJ
CoreCoroutine ACCore::coroutine(bool continuePrevious, ErrorConsumer& errors) {
    acMatrix.setAccounting(circuit.tables().accounting());
    
    
    auto n = circuit.unknownCount(); 
    // Make sure structures are large enough
    acSolution.resize(n+1);
    
    // Compute operating point or evaluate at stored solution
    auto [opOk, finish, stop] = params.opParams.solve ? opCore_.run(continuePrevious, errors) : opCore_.evaluate(true, errors);
    if (!opOk) {
        errors.push(AcOperatingPointFailed{});
        co_yield CoreState::Aborted;
        co_return;
    }

    auto& options = circuit.simulatorOptions().core();
    Int debug = options.smsig_debug;

    if (debug>0) {
        Simulator::dbg() << "Starting AC small-signal analysis.\n";
    }
    
    // Evaluate resistive and reactive Jacobian, bypass is not allowed
    EvalSetup esReactive { 
        // Inputs
        .solution = &dcSolution, 
        .states = &dcStates, 
        
        // Evaluation type reported to the model
        .acAnalysis = true, 
        
        // Evaluation 
        .enableLimiting = false, 
        .evaluateResistiveJacobian = true, 
        .evaluateReactiveJacobian = true, 
    };

    LoadSetup lsReactive { 
        // Outputs
        .loadResistiveJacobian = false, 
        .loadReactiveJacobian = true, 
        .acResidual = acSolution.data()
    };

    // Copy OP Jacobian to real part of acMatrix, zero out imaginary part
    auto nnz = dcJacobian.nnz();
    auto Jr = dcJacobian.axData();
    auto M = acMatrix.axData();
    for(decltype(nnz) i=0; i<nnz; i++) {
        M[i] = Jr[i];
    }
    
    // Evaluate Jacobians 
    // Actually we only need to evaluate the reactive Jacobian 
    // because the resistive part was evaluated by OP analysis
    // We do both here in case OpenVAF-Reloaded has bugs with this corner case :)
    if (!circuit.evalAndLoad(commons, &esReactive, nullptr, nullptr, errors)) {
        // Load error
        errors.push(AcEvalAndLoadFailed{});
        if (debug>0) {
            Simulator::dbg() << "Error in AC Jacobian evaluation.\n";
        }
        co_yield CoreState::Aborted;
        co_return;
    }

    // Handle Abort, Finish, Stop
    if (esReactive.data.requests.abort) {
        if (debug>0) {
            Simulator::dbg() << "Abort requested during AC Jacobian evaluation. Exiting.\n";
        }
        co_yield CoreState::Aborted;
        co_return;
    }
    if (esReactive.data.requests.finish) {
        if (debug>0) {
            Simulator::dbg() << "Finish requested during AC Jacobian evaluation.\n";
        }
        finish = true;
    }
    if (esReactive.data.requests.stop) {
        if (debug>0) {
            Simulator::dbg() << "Stop requested during AC Jacobian evaluation.\n";
        }
        stop = true;
    }

    // Create sweeper
    ScalarSweep sweeper;
    if (!sweeper.setup(params, errors)) {
        errors.push(AcSweepSetupFailed{});
        co_yield CoreState::Aborted;
        co_return;
    }
    if (progressReporter) {
        progressReporter->setValueFormat(ProgressReporter::ValueFormat::Scientific, 6);
        progressReporter->setValueDecoration("", "Hz");    
    }
    initProgress(sweeper.count(), 0);
    
    // Frequency sweep
    sweeper.reset();
    bool finished = false;
    frequency = -1.0;
    std::stringstream ss;
    ss << std::scientific << std::setprecision(4);
    bool error = false;
    do {
        // Compute should always succeed
        Value v;
        if (!sweeper.compute(v, errors)) {
            errors.push(AcSweepComputeFailed{});
            error = true;
            break;
        }

        // The value, however, must be convertible to real
        if (!v.convertInPlace(Value::Type::Real)) {
            errors.push(AcBadFrequency{});
            if (debug>0) {
                Simulator::dbg() << "Frequency value cannot be converted to real.\n";
            }
            error = true;
            break;
        }
        frequency = v.val<Real>();
        double omega = 2*std::numbers::pi*frequency;

        if (debug>0) {
            ss.str(""); ss << frequency;
            Simulator::dbg() << "frequency=" << ss.str() << "\n";
        }

        // Zero out imaginary part, and RHS. 
        // Because the real part is taken from OP Jacobian it includes
        // the shunt resistors. 
        // Load imaginary part and AC residual. 
        acMatrix.zero(Component::Imaginary);
        zero(acSolution);
        lsReactive.reactiveJacobianFactor = omega;
        if (!circuit.evalAndLoad(commons, nullptr, &lsReactive, nullptr, errors)) {
            // Load error
            errors.push(AcEvalAndLoadFailed{});
            if (debug>0) {
                Simulator::dbg() << "Error in AC Jacobian load.\n";
            }
            error = true;
            break;
        }

        // Load delay line contributions
        auto nDelay = circuit.delayHistoryCount();
        if (nDelay>0) {
            for(decltype(nDelay) i=0; i<nDelay; i++) {
                // Get input and output unknowns
                auto inU = delayLines_.inputUnknown(i);
                auto outU = delayLines_.outputUnknown(i);
                // Equation -out + exp(-j w delay) in = 0
                // Get Jacobian Pointers
                auto [outIn, outOut] = delayBindings_[i];
                // Load Jacobian, set values, not add because we are the sole contributor to this equation
                // Also op Jacobian left a real value in outIn which should be overwritten
                *outIn = std::exp(Complex(0, - omega * delayLines_.delay(i)));
                // outOut is kept as loaded by op 
            }
        }

        // Set bucket to 0
        acSolution[0] = 0.0;

        // Change sign of residual because it is on the RHS
        // and we need the small signal response with the correct sign
        VectorView acSolutionView(acSolution);
        acSolutionView.scale(-1.0);
        
        if (debug>=100) {
            Simulator::dbg() << "Linear system at frequency " << frequency << "\n";
            acMatrix.dump(Simulator::dbg(), dataWithoutBucket(acSolution, bucketSize)); 
            Simulator::dbg() << "\n";
        }

        // Check if matrix entries are finite, no need to check RHS 
        // since we loaded it without any computation (i.e. we only used mag and phase)
        if (options.matrixcheck && !acMatrix.isFinite(true, true, errors)) {
            errors.push(AcMatrixError{});
            if (debug>0) {
                Simulator::dbg() << "A matrix entry is not finite.\n";
            }
            error = true;
            break;
        }

        // Factor
        bool forceFullFactorization = false;
        if (cxSolver_->isFactored()) {
            // Refactor (if possible). A refactor failure is not fatal here.
            if (!cxSolver_->refactor(errors)) {
                // Failed, try again by fully factoring
                forceFullFactorization = true;
            }
        }
        if (forceFullFactorization || !cxSolver_->isFactored()) {
            // Full factorization
            if (!cxSolver_->factor(errors)) {
                // Failed, give up
                errors.push(AcMatrixError{});
                if (debug>0) {
                    Simulator::dbg() << "LU factorization failed.\n";
                }
                error = true;
                break;
            }
            // Full factorization recovered, drop the non-fatal refactor error
            if (forceFullFactorization) {
                errors.clear();
            }
        }
        // Check if matrix is singular
        if (options.rcondcheck>0) {
            auto [rcondOk, rcond] = cxSolver_->rcond(errors);
            if (!rcondOk) {
                errors.push(AcMatrixError{});
                if (debug>0) {
                    Simulator::dbg() << "Condition number estimation failed.\n";
                }
                error = true;
                break;
            }
            if (rcond<options.rcondcheck) {
                if (debug>0) {
                    Simulator::dbg() << "Matrix is close to singular.\n";
                }
                errors.push(AcSingularMatrix{});
                error = true;
                break;
            }
        }

        // Solve, set bucket to 0.0
        if (!cxSolver_->solve(dataWithoutBucket(acSolution, bucketSize), errors)) {
            errors.push(AcMatrixError{});
            if (debug>2) {
                Simulator::dbg() << "Failed to solve factored system.\n";
            }
            error = true;
            break;
        }
        acSolution[0] = 0.0;

        if (options.solutioncheck && !acMatrix.isFinite(dataWithoutBucket(acSolution, bucketSize), true, true, errors)) {
            errors.push(AcSolutionNotFinite{});
            if (options.smsig_debug) {
                Simulator::dbg() << "A solution entry is not finite. Solver failed.\n";
            }
            error = true;
            break;
        }
        
        // Dump solution point
        if (params.write && !Simulator::noOutput() && outfile) {
            if (!outfile->addPoint(errors)) {
                error = true;
                break;
            }
        }
        
        finished = sweeper.advance();
        
        setProgress(sweeper.at(), frequency);
    } while (!finished && !error);
    
    if (debug>0) {
        Simulator::dbg() << "AC frequency sweep " << (finished ? "completed" : "exited prematurely") << ".\n";
    }

    // No need to bind resistive Jacobian enatries.
    // OP analysis will still work fine, even in sweep.
    // We only changed the bindings of the reactive Jacobian entries.

    // Invoke the final step via opCore
    if (finished && (
            (finalStepGate==FinalStepGate::Yes) ||
            (finalStepGate==FinalStepGate::OnFinish && finish)
        ) &&
        circuit.checkFlags(Circuit::Flags::GatedGlobalEvents) && circuit.checkFlags(Circuit::Flags::FinalStep)
    ) {
        auto [ok, aborted] = opCore_.finalEvaluation(errors);
        if (!ok || aborted) {
            co_yield CoreState::Aborted;
            co_return;
        }
    }

    if (!finished) {
        errors.push(AcSweepAborted{frequency});
        co_yield CoreState::Aborted;
        co_return;
    }

    if (finish) {
        co_yield CoreState::Finished;
    } else if (stop) {
        co_yield CoreState::Stopped;
    }
}

std::tuple<bool, bool, bool> ACCore::run(bool continuePrevious, ErrorConsumer& errors) {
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

void ACCore::dump(std::ostream& os) const {
    AnalysisCore::dump(os);
    os << "  Results\n";
    auto n = circuit.unknownCount();
    for(decltype(n) i=1; i<=n; i++) {
        auto rn = circuit.reprNode(i);
        auto c = acSolution.data()[i];
        os << "    " << rn->name() << " : " << c.real();
        if (c.imag()>=0) {
            os << "+";
        }
        os << c.imag();
        os << "i\n";
    }
}

}
