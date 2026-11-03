#include <iomanip>
#include <cmath>
#include <filesystem>
#include "coredcxf.h"
#include "simulator.h"
#include "common.h"

namespace NAMESPACE {

// Default parameters
DCXFParameters::DCXFParameters() {
    opParams.write = 0;
}

template<> int Introspection<DCXFParameters>::setup() {
    registerMember(out);
    registerMember(write);
    registerNamedMember(opParams.write, "writeop");
    registerNamedMember(opParams.nodeset, "nodeset");
    registerNamedMember(opParams.store, "store");
    registerNamedMember(opParams.solve, "opsolve");
    registerNamedMember(opParams.solver, "solver");
    
    return 0;
}
instantiateIntrospection(DCXFParameters);


DCXFCore::DCXFCore(
    OutputDescriptorResolver& parentResolver, DCXFParameters& params, OperatingPointCore& opCore, 
    std::unordered_map<Id,size_t>& sourceIndex, Circuit& circuit, CommonData& commons, 
    CSCRealMatrix& jacobian, Vector<double>& incrementalSolution, 
    std::vector<Instance*>& sources, Vector<double>& tf, 
    Vector<double>& yin, Vector<double>& zin
) : AnalysisCore(parentResolver, circuit, commons), params(params), outfile(nullptr), opCore_(opCore), sourceIndex(sourceIndex), 
    jacobian(jacobian), incrementalSolution(incrementalSolution), 
    sources(sources), tf(tf), yin(yin), zin(zin) {
    
    // Set analysis type for the initial operating point analysis
    auto& elsSystem = opCore_.solver().evalSetup();
    elsSystem.staticAnalysis = true;
    elsSystem.dcAnalysis = false;
    elsSystem.acAnalysis = true;

    // OP solution is finalized after the transfer functions are computed
    opCore_.enableFinalize(false);
}

DCXFCore::~DCXFCore() {
    outfile.reset();
}

bool DCXFCore::resolveOutputDescriptors(bool strict, ErrorConsumer& errors) {
    // Clear output sources
    outputSources.clear();
    // Clear source instance pointers, initialize to nullptrs
    sources.clear();
    sources.resize(sourceIndex.size(), nullptr);
    // Resolve output descriptors
    bool ok = true; 
    for (auto it = outputDescriptors.cbegin(); it != outputDescriptors.cend(); ++it) {
        Id name;
        size_t ndx;
        Instance *inst;
        switch (it->type) {
            case OutdTf:
            case OutdZ:    
            case OutdY:
                // Get instance name and index
                name = it->idNdx.id;
                ndx = it->idNdx.ndx;
                // Find instance
                inst = circuit.findInstance(name);
                sources[ndx] = inst;
                if (strict) {
                    if (!inst) {
                        errors.push(DcxfSourceNotFound{name});
                        ok = false;
                        break;
                    }
                }
                // Instance found, but is not a source... this is always an error
                if (inst && !inst->model()->device()->isSource()) {
                    errors.push(DcxfNotSource{name});
                    ok = false;
                    break;
                }
                // No instance and we reached this point, create constant source
                if (!inst) {
                    outputSources.emplace_back(it->name);
                }
                break;
        }
        if (!ok) {
            break;
        }
        switch (it->type) {
        case OutdTf:
            outputSources.emplace_back(&tf, ndx, it->name);
            break;
        case OutdZ:
            outputSources.emplace_back(&zin, ndx, it->name);
            break;
        case OutdY:
            outputSources.emplace_back(&yin, ndx, it->name);
            break; 
        default:
            // Delegate to parent
            ok = parentResolver.resolveOutputDescriptor(*it, outputSources, strict, errors);
        }
        if (!ok) {
            break;
        }
    }
    return ok;
}

bool DCXFCore::addDefaultOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (savesCount==0) {
        return addAllTfZin(PTSave("default", Id(), Id()), sourceIndex, errors);
    }
    return true;
}

bool DCXFCore::initializeOutputs(const std::string& name, ErrorConsumer& errors) {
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
        outfile->setPlotname("DC Transfer Function Analysis");
    }
    if (!outfile->prologue(errors)) {
        return false;
    }

    return true;
}

bool DCXFCore::finalizeOutputs(ErrorConsumer& errors) {
    if (outfile) {
        bool ok = outfile->epilogue(errors);
        outfile.reset();
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool DCXFCore::deleteOutputs(Id name, ErrorConsumer& errors) {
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
    
bool DCXFCore::rebuild(ErrorConsumer& errors) {
    return true;
}

// System of equations is 
//   G(x) dx  = dJ
CoreCoroutine DCXFCore::coroutine(bool continuePrevious, ErrorConsumer& errors) {
    initProgress(1, 0);

    jacobian.setAccounting(circuit.tables().accounting());

    // Make sure structures are large enough
    incrementalSolution.resize(circuit.unknownCount()+1);
    tf.resize(sources.size());
    yin.resize(sources.size());
    zin.resize(sources.size());

    // Get output unknowns
    auto [ok, up, un] = getDiffNodePair(params.out, errors);
    if (!ok) {
        co_yield CoreState::Aborted;
        co_return;
    }

    // Compute operating point or evaluate at stored solution
    auto [opOk, finish, stop] = params.opParams.solve ? opCore_.run(continuePrevious, errors) : opCore_.evaluate(true, errors);
    if (!opOk) {
        errors.push(DcxfOperatingPointFailed{});
        co_yield CoreState::Aborted;
        co_return;
    }

    auto& options = circuit.simulatorOptions().core();
    Int debug = options.smsig_debug;

    if (debug>0) {
        Simulator::dbg() << "Starting DC transfer function analysis.\n";
    }

    // Jacobian is factored by the op core when it solves, otherwise we factor it
    if (!params.opParams.solve && !opCore_.solver().linearSolver()->factor(errors)) {
        errors.push(DcxfMatrixError{});
        co_yield CoreState::Aborted;
        co_return;
    }

    // Get RHS vector
    auto rhsVec = incrementalSolution.data();

    // Go through all listed sources, compute TF, Zin, and Yin
    auto nSrc = sources.size();
    bool error = false;
    for(decltype(nSrc) i=0; i<nSrc; i++) {
        // Prepare RHS
        zero(incrementalSolution);

        // Get instance
        auto inst = sources[i];
        // No instance, continue to next
        if (!inst) {
            continue;
        }

        if (debug>0) {
            Simulator::dbg() << "Computing response to '" << std::string(inst->name()) << "'.\n";
        }

        // Get excitation equations and response unknowns
        auto [e1, e2] = inst->sourceExcitation(circuit);
        auto [r1, r2] = inst->sourceResponse(circuit);
        
        // Set RHS
        rhsVec[e1] += inst->scaledUnityExcitation();
        rhsVec[e2] -= inst->scaledUnityExcitation();

        if (debug>=100) {
            Simulator::dbg() << "Linear system for instance " << inst->name() << "\n";
            jacobian.dump(Simulator::dbg(), dataWithoutBucket(incrementalSolution, bucketSize)); 
            Simulator::dbg() << "\n";
        }

        // Solve (reuses the factorization built by the op core)
        if (!opCore_.solver().linearSolver()->solve(dataWithoutBucket(incrementalSolution, bucketSize), errors)) {
            errors.push(DcxfMatrixError{});
            error = true;
            break;
        }
        
        // Set bucket to 0
        rhsVec[0] = 0.0;

        if (options.solutioncheck && !jacobian.isFinite(dataWithoutBucket(incrementalSolution, bucketSize), true, true, errors)) {
            errors.push(DcxfSolutionNotFinite{});
            if (options.smsig_debug) {
                Simulator::dbg() << "A solution entry is not finite. Solver failed.\n";
            }
            error = true;
            break;
        }
        
        // Compute TF from the particular source's excitation given by the mag parameter
        // to the specified output. We set the excitation to scaledUnityExcitation()
        // which means that we are exciting for mag=1. 
        tf[i] = rhsVec[up] - rhsVec[un];

        // Compute Yin and Zin
        if (inst->model()->device()->isVoltageSource()) {
            // Voltage source excitation
            // We get as response the total current flowing into the + node 
            // of all parallel instances combined. Need to negate the value 
            // to get the current flowing into the surrounding circuit. 
            // To get the actual admittance we need to divide by the total 
            // excitation introduced by all of the source's parallel instances. 
            yin[i] = -(rhsVec[r1] - rhsVec[r2])*inst->responseScalingFactor()/inst->scaledUnityExcitation();
            if (yin[i]!=0.0) {
                zin[i] = 1.0/yin[i];
            } else {
                // Infinity
                zin[i] = 1e20;
            }
        } else {
            // Current source excitation
            // We get as response the voltage between the node where the current is pulled 
            // and the node where the current is pushed. This is the negative of the voltage 
            // we are interested in to compute Zin. 
            // To get the actual impedance we need to divide by the total 
            // excitation introduced by all of the source's parallel instances. 
            zin[i] = -(rhsVec[r1] - rhsVec[r2])*inst->responseScalingFactor()/inst->scaledUnityExcitation();
            if (zin[i]!=0.0) {
                yin[i] = 1.0/zin[i];
            } else {
                // Infinity
                yin[i] = 1e20;
            }
        }
    }

    if (debug>0) {
        if (error) {
            Simulator::dbg() << "DC transfer function analysis " << (error ? "exited prematurely" : "completed") << ".\n";
        }
    }
    
    // Dump solution
    if (params.write && !Simulator::noOutput() && outfile) {
        if (!outfile->addPoint(errors)) {
            co_yield CoreState::Aborted;
            co_return;
        }
    }

    // Finalize OP solution (final step, accept, write) after the transfer functions are computed
    if (!error) {
        auto finalStep =
            finalStepGate==FinalStepGate::Yes ||
            (finalStepGate==FinalStepGate::OnFinish && finish);
        if (!opCore_.finalizeSolution(finalStep, errors)) {
            co_yield CoreState::Aborted;
            co_return;
        }
    }

    setProgress(1);

    if (error) {
        co_yield CoreState::Aborted;
        co_return;
    }

    if (finish) {
        co_yield CoreState::Finished;
    } else if (stop) {
        co_yield CoreState::Stopped;
    }
}

std::tuple<bool, bool, bool> DCXFCore::run(bool continuePrevious, ErrorConsumer& errors) {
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

void DCXFCore::dump(std::ostream& os) const {
    AnalysisCore::dump(os);
    os << "  Results\n";
    auto nSrc = sources.size();
    for(decltype(nSrc) i=0; i<nSrc; i++) {
        auto inst = sources[i];
        if (!inst) {
            continue;
        }
        os << "    tf(" << inst->name() << ") " << tf[i] << "\n";
        os << "    zin(" << inst->name() << ") " << zin[i] << "\n";
        os << "    yin(" << inst->name() << ") " << yin[i] << "\n";
    }
}


}
