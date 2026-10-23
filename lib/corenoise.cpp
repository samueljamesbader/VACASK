#include <iomanip>
#include <cmath>
#include <filesystem>
#include "corenoise.h"
#include "simulator.h"
#include "coresweep.h"
#include "context.h"
#include "common.h"
#include <numbers>

namespace NAMESPACE {

// Default parameters
NoiseParameters::NoiseParameters() {
    opParams.write = 0;
}

template<> int Introspection<NoiseParameters>::setup() {
    registerMember(out);
    registerMember(in);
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
instantiateIntrospection(NoiseParameters);


NoiseCore::NoiseCore(
    OutputDescriptorResolver& parentResolver, NoiseParameters& params, OperatingPointCore& opCore,
    std::unordered_map<std::pair<Id, Id>, size_t>& contributionOffset,
    Circuit& circuit, CommonData& commons,
    CSCRealMatrix& dcJacobian, VectorRepository<double>& dcSolution, VectorRepository<double>& dcStates,
    CSCComplexMatrix& acMatrix, Vector<Complex>& acSolution,
    Vector<double>& results, double& powerGain, double& outputNoise,
    DelayLines& delayLines, DelayMatrixBindings<Complex*>& delayBindings
) : AnalysisCore(parentResolver, circuit, commons), params(params), outfile(nullptr), opCore_(opCore),
    dcSolution(dcSolution), dcStates(dcStates), dcJacobian(dcJacobian),
    acMatrix(acMatrix), acSolution(acSolution),
    contributionOffset(contributionOffset),
    results(results), powerGain(powerGain), outputNoise(outputNoise),
    delayLines_(delayLines), delayBindings_(delayBindings),
    resolver_(circuit), cxSolver_(nullptr) {

    // Set analysis type for the initial operating point analysis
    auto& elsSystem = opCore_.solver().evalSetup();
    elsSystem.staticAnalysis = true;
    elsSystem.dcAnalysis = false;
    elsSystem.noiseAnalysis = true;

    acMatrix.setResolver(&resolver_);
}

NoiseCore::~NoiseCore() {
    outfile.reset();
}

bool NoiseCore::resolveOutputDescriptors(bool strict, ErrorConsumer& errors) {
    // Clear output sources
    outputSources.clear();
    // Clear contribution offsets
    contributionOffset.clear();
    size_t atOffset = 2;
    // Clear results
    results.clear();
    // Resolve output descriptors
    bool ok = true; 
    for (auto it = outputDescriptors.cbegin(); it != outputDescriptors.cend(); ++it) {
        Id name;
        Id contrib;
        ParameterIndex contribIndex;
        bool found;
        size_t ndx;
        Instance *inst;
        switch (it->type) {
            case OutdNoiseContribInst:
                name = it->id;
                // Find instance
                inst = circuit.findInstance(name);
                if (strict) {
                    if (!inst) {
                        errors.push(NoiseInstanceNotFound{name});
                        ok = false;
                        break;
                    }
                }
                if (inst) {
                    // Add to contribution offsets
                    auto [insIt, inserted] = contributionOffset.insert({{name, Id()}, contributionOffset.size()});
                    outputSources.emplace_back(&results, insIt->second, it->name);
                } else {
                    // Instance not found, constant source
                    outputSources.emplace_back(it->name);
                }
                break;
            case OutdNoiseContribInstPartial:
                name = it->idId.id1;
                contrib = it->idId.id2;
                // Find instance
                inst = circuit.findInstance(name);
                if (strict && !inst) {
                    errors.push(NoiseInstanceNotFound{name});
                    ok = false;
                    break;
                }
                // Find contrib
                if (inst) {
                    std::tie(contribIndex, found) = inst->uniqueNoiseSourceIndex(contrib);
                    if (strict && !found) {
                        errors.push(NoiseContribNotFound{name, contrib});
                        ok = false;
                        break;
                    }
                    if (found) {
                        // Add to contribution offsets
                        auto [insIt, inserted] = contributionOffset.insert({{name, contrib}, contributionOffset.size()});
                        outputSources.emplace_back(&results, insIt->second, it->name);
                    } else {
                        // Contribution not found, constant source
                        outputSources.emplace_back(it->name);
                    }
                } else {
                    // Instance not found, constant source
                    outputSources.emplace_back(it->name);
                }
                break;
            case OutdFrequency:
                outputSources.emplace_back(&frequency, it->name);
                break;
            case OutdOutputNoise:
                outputSources.emplace_back(&outputNoise, it->name);
                break;
            case OutdPowerGain:
                outputSources.emplace_back(&powerGain, it->name);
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

bool NoiseCore::addCoreOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (!addOutputDescriptor(OutputDescriptor(OutdFrequency, "frequency"))) {
        errors.push(CoreAddOutputDescriptor{"frequency"});
        return false;
    }
    if (!addOutputDescriptor(OutputDescriptor(OutdOutputNoise, "onoise"))) {
        errors.push(CoreAddOutputDescriptor{"output noise"});
        return false;
    }
    if (!addOutputDescriptor(OutputDescriptor(OutdPowerGain, "gain"))) {
        errors.push(CoreAddOutputDescriptor{"gain"});
        return false;
    }
    return true;
}

bool NoiseCore::addDefaultOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (savesCount==0) {
        // Add total noise contributions of all instances (details=false)
        return addAllNoiseContribInst(PTSave("default", Id(), Id()), false, errors);
    }
    return true;
}

bool NoiseCore::initializeOutputs(const std::string& name, ErrorConsumer& errors) {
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
        outfile->setPlotname("Small-Signal Noise Analysis");
    }
    if (!outfile->prologue(errors)) {
        return false;
    }

    return true;
}

bool NoiseCore::finalizeOutputs(ErrorConsumer& errors) {
    if (outfile) {
        bool ok = outfile->epilogue(errors);
        outfile.reset();
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool NoiseCore::deleteOutputs(Id name, ErrorConsumer& errors) {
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
    
bool NoiseCore::rebuild(ErrorConsumer& errors) {
    // AC analysis matrix
    if (!acMatrix.rebuild(circuit.sparsityMap(), circuit.unknownCount(), errors)) {
        return false;
    }

    // Delay lines: bind this core's complex bindings into acMatrix.
    // The shared DelayLines object is already sized here - it is scaled by
    // OperatingPointCore::rebuild(), which SmallSignal::rebuildCores() always
    // runs before this core's rebuild(). Do not call delayLines_.scale() again.
    if (!delayLines_.bindToMatrix(acMatrix, std::nullopt, delayBindings_, errors)) {
        errors.push(NoiseDelayBindFailed{});
        return false;
    }

    // Resistive Jacobian entries remain bound to OP Jacobian,
    // reactive parts will be bound to imaginary entries of acMatrix
    if (!circuit.bind(nullptr, Component::Real, std::nullopt, &acMatrix, Component::Imaginary, std::nullopt, nullptr, errors)) {
        errors.push(NoiseBindFailed{});
        return false;
    }

    return true;
}

// System of equations is 
//   (G(x) + i C(x)) dx = dJ
CoreCoroutine NoiseCore::coroutine(bool continuePrevious, ErrorConsumer& errors) {
    acMatrix.setAccounting(circuit.tables().accounting());
    
    auto n = circuit.unknownCount(); 
    // Make sure structures are large enough
    acSolution.resize(n+1);
    results.resize(contributionOffset.size());
    zero(results);
    
    // Get output unknowns
    auto [outOk, up, un] = getDiffNodePair(params.out, errors);
    if (!outOk) {
        co_yield CoreState::Aborted;
        co_return;
    }

    // Get input source
    auto [inOk, inputSource] = getExcitation(params.in, errors);
    if (!inOk) {
        co_yield CoreState::Aborted;
        co_return;
    }

    // Compute operating point or evaluate at stored solution
    auto [opOk, finish, stop] = params.opParams.solve ? opCore_.run(continuePrevious, errors) : opCore_.evaluate(true, errors);
    if (!opOk) {
        errors.push(NoiseOperatingPointFailed{});
        co_yield CoreState::Aborted;
        co_return;
    }

    auto& options = circuit.simulatorOptions().core();
    Int debug = options.smsig_debug;

    if (debug>0) {
        Simulator::dbg() << "Starting small-signal noise analysis.\n";
    }
    
    // Evaluate resistive and reactive Jacobian, evaluate noise, bypass is not allowed
    EvalSetup esReactNoise { 
        // Inputs, can be set here (we do not rotate)
        .solution = &dcSolution, 
        .states = &dcStates, 
        
        // Evaluation type reported to the model
        .noiseAnalysis = true, 

        // Evaluation 
        .enableLimiting = false, 
        .evaluateResistiveJacobian = true, 
        .evaluateReactiveJacobian = true, 
        .evaluateNoise = true, 
    };

    LoadSetup lsReacNoise { 
        // Outputs
        .loadResistiveJacobian = false, 
        .loadReactiveJacobian = true, 
    };

    // Copy OP Jacobian to real part of acMatrix, zero out imaginary part. 
    // Because the real part is taken from OP Jacobian it includes
    // the shunt resistors. 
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
    if (!circuit.evalAndLoad(commons, &esReactNoise, nullptr, nullptr, errors)) {
        // Load error
        errors.push(NoiseEvalAndLoadFailed{});
        if (debug>0) {
            Simulator::dbg() << "Error in AC Jacobian / noise evaluation.\n";
        }
        co_yield CoreState::Aborted;
        co_return;
    }

    // Handle Abort, Finish, Stop
    if (esReactNoise.data.requests.abort) {
        if (debug>0) {
            Simulator::dbg() << "Abort requested during AC Jacobian / noise  evaluation. Exiting.\n";
        }
        co_yield CoreState::Aborted;
        co_return;
    }
    if (esReactNoise.data.requests.finish) {
        if (debug>0) {
            Simulator::dbg() << "Finish requested during AC Jacobian / noise evaluation.\n";
        }
        finish = true;
    }
    if (esReactNoise.data.requests.stop) {
        if (debug>0) {
            Simulator::dbg() << "Stop requested during AC Jacobian / noise evaluation.\n";
        }
        stop = true;
    }

    // Create sweeper, put it in unique ptr to free it when method returns
    ScalarSweep sweeper;
    if (!sweeper.setup(params, errors)) {
        errors.push(NoiseSweepSetupFailed{});
        co_yield CoreState::Aborted;
        co_return;
    }
    if (progressReporter) {
        progressReporter->setValueFormat(ProgressReporter::ValueFormat::Scientific, 6);
        progressReporter->setValueDecoration("", "Hz");    
    }
    initProgress(sweeper.count(), 0);
    
    buildNoiseTable(contributionOffset, noiseTable_);
    Vector<double> noiseDensity(noiseTable_.maxSources);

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
            errors.push(NoiseSweepComputeFailed{});
            error = true;
            break;
        }

        // The value, however, must be convertible to real
        if (!v.convertInPlace(Value::Type::Real)) {
            errors.push(NoiseBadFrequency{});
            error = true;
            break;
        }
        frequency = v.val<Real>();
        double omega = 2*std::numbers::pi*frequency;
        
        if (debug>0) {
            ss.str(""); ss << frequency;
            Simulator::dbg() << "frequency=" << ss.str() << "\n";
        }

        // Load AC matrix, we must update the imaginary part only
        acMatrix.zero(Component::Imaginary);
        lsReacNoise.reactiveJacobianFactor = omega;
        if (!circuit.evalAndLoad(commons, nullptr, &lsReacNoise, nullptr, errors)) {
            // Load error
            errors.push(NoiseEvalAndLoadFailed{});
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
                // Equation -out + exp(-j w delay) in = 0
                // Get Jacobian Pointers
                auto [outIn, outOut] = delayBindings_[i];
                // Load Jacobian, set values, not add because we are the sole contributor to this equation
                // Also op Jacobian left a real value in outIn which should be overwritten
                *outIn = std::exp(Complex(0, - omega * delayLines_.delay(i)));
                // outOut is kept as loaded by op
            }
        }

        if (debug>=101) {
            Simulator::dbg() << "Linear system matrix\n";
            acMatrix.dump(Simulator::dbg()); 
            Simulator::dbg() << "\n";
        }

        // Check if matrix entries are finite, no need to check RHS 
        // since we loaded it without any computation (i.e. we only used mag and phase)
        if (options.matrixcheck && !acMatrix.isFinite(true, true, errors)) {
            errors.push(NoiseMatrixError{});
            if (debug>2) {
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
                errors.push(NoiseMatrixError{});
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
                errors.push(NoiseMatrixError{});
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
                errors.push(NoiseSingularMatrix{});
                error = true;
                break;
            }
        }

        // Solve adjoint system with response on RHS
        zero(acSolution);
        acSolution[up] += 1.0;
        acSolution[un] -= 1.0;

        if (debug>=100) {
            Simulator::dbg() << "Linear system for adjoint solve\n";
            acMatrix.dump(Simulator::dbg(), dataWithoutBucket(acSolution, bucketSize));
            Simulator::dbg() << "\n";
        }

        // Solve transposed system, set bucket to 0.0
        if (!cxSolver_->tsolve(dataWithoutBucket(acSolution, bucketSize), errors)) {
            errors.push(NoiseMatrixError{});
            if (debug>2) {
                Simulator::dbg() << "Failed to solve adjoint factored system.\n";
            }
            error = true;
            break;
        }
        acSolution[0] = 0.0;

        if (options.solutioncheck && !acMatrix.isFinite(dataWithoutBucket(acSolution, bucketSize), true, true, errors)) {
            errors.push(NoiseSolutionNotFinite{});
            if (options.smsig_debug) {
                Simulator::dbg() << "An adjoint solution entry is not finite. Solver failed.\n";
            }
            error = true;
            break;
        }

        // Power gain from the adjoint solution, no extra solve needed
        auto [e1, e2] = inputSource->sourceExcitation(circuit);

        // Power gain
        // For $mfactor!=1 this gain is from the sources magnitude to the output.
        // For a voltage source $mfactor has no effect.
        // For a current source $mfactor actually increases the excitation $mfactor times
        // so the obtained gain is $mfactor times greater compared to the one obtained
        // for $mfactor=1.
        // Effectively this means the gain is measured from the source's mag value to
        // the specified output.
        auto tf = inputSource->scaledUnityExcitation() * (acSolution[e1] - acSolution[e2]);
        powerGain = std::abs(tf);
        powerGain *= powerGain;

        // Set total output noise to 0
        outputNoise = 0.0;

        // Zero results vector
        zero(results);

        // Go through all instances with noise sources
        for(auto& entry : noiseTable_.instances) {
            auto inst = entry.inst;
            auto nSources = entry.nSources;

            if (debug>1) {
                Simulator::dbg() << "  instance '" << std::string(inst->name()) << "'\n";
            }

            // Collect noise excitations
            if (!inst->loadNoise(circuit, frequency, noiseDensity.data())) {
                errors.push(NoisePsdFailed{});
                if (debug>0) {
                    Simulator::dbg() << "Failed to compute noise.\n";
                }
                error = true;
                break;
            }

            // Go through all noise sources
            auto sources = noiseTable_.sources.data() + entry.firstSource;
            double sourceContribution = 0.0;
            double totalInstanceContribution = 0.0;
            for(decltype(nSources) ndx=0; ndx<nSources; ndx++) {
                auto& src = sources[ndx];
                if (debug>1) {
                    Simulator::dbg() << "    contribution '" << std::string(inst->noiseSourceName(ndx)) 
                                     << "' psd=" << noiseDensity[ndx];
                    if (src.slot!=NoiseTable::noSlot) {
                        Simulator::dbg() << " ndx=" << src.slot;
                    }
                    Simulator::dbg() << "\n";
                }

                // Gain from noise source to output, from the adjoint solution
                auto tf = acSolution[src.e1] - acSolution[src.e2];
                auto gain = std::abs(tf);
                gain *= gain;
                
                // Contribution - take absolute value of noise power spectral density (it may be negative). 2
                // See Coram et. al., Flicker Noise Formulations in Compact Models, IEEE TCAD, vol 39, 2020. 
                sourceContribution = gain * std::abs(noiseDensity[ndx]);
                totalInstanceContribution += sourceContribution;

                // Add to source contribution
                if (src.slot!=NoiseTable::noSlot) {
                    results[src.slot] += sourceContribution;
                    if (debug>1) {
                        Simulator::dbg() << "      gain=" << gain << " total=" << results[src.slot] << "\n";
                    }
                }
            }
            // End of noise sources loop

            // Store total instance contribution
            if (entry.totalSlot!=NoiseTable::noSlot) {
                results[entry.totalSlot] = totalInstanceContribution;
                if (debug>1) {
                    Simulator::dbg() << "    instance total=" << results[entry.totalSlot] << "\n";
                }
            }

            // Add to output noise
            outputNoise += totalInstanceContribution;
        }
        // End of instances loop
        
        if (error) {
            break;
        }

        // std::cout << "total = " << outputNoise << "\n";

        // Dump solution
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
        Simulator::dbg() << "Noise frequency sweep " << (finished ? "completed" : "exited prematurely") << ".\n";
    }

    // No need to bind resistive Jacobian entries.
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
        errors.push(NoiseSweepAborted{frequency});
        co_yield CoreState::Aborted;
        co_return;
    }

    if (finish) {
        co_yield CoreState::Finished;
    } else if (stop) {
        co_yield CoreState::Stopped;
    }
}

std::tuple<bool, bool, bool> NoiseCore::run(bool continuePrevious, ErrorConsumer& errors) {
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

void NoiseCore::dump(std::ostream& os) const {
    AnalysisCore::dump(os);
    os << "  Results\n";
    os << "    Output noise: " << outputNoise << "\n";
    os << "    Power gain: " << powerGain << "\n";
    for(auto& it : contributionOffset) {
        auto [inst, contrib] = it.first;
        auto ndx = it.second;
        if (contrib) {
            os << "    n("+std::string(inst)+","+std::string(contrib)+") " << results[ndx] << "\n";
        } else {
            os << "    n("+std::string(inst)+") " << results[ndx] << "\n";
        }
    }
}

}
