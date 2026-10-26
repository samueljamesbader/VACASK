#include <stdexcept>
#include "an.h"
#include "simulator.h"
#include "common.h"

namespace NAMESPACE {

Analysis::Analysis(const std::string& name, Circuit& circuit, PTAnalysis& ptAnalysis) 
    : name_(name), circuit(circuit), sweeper(circuit, ptAnalysis.sweeps()), 
      ptAnalysis(ptAnalysis), progressReporter(nullptr) {
    prefixedName_ = name_;
}

void Analysis::setFileNamePrefix(const std::string& pfx) { 
    prefixedName_ = pfx + name_; 
};

bool Analysis::registerFactory(Id name, Analysis::AnalysisFactory factory) {
    auto [it, inserted] = getRegistry().insert(std::make_pair(name, factory));
    return inserted;
}

Analysis* Analysis::create(
    PTAnalysis& ptAnalysis, 
    Circuit& circuit, Status& s
) {
    auto it = getRegistry().find(ptAnalysis.typeName());
    if (it==getRegistry().end()) {
        s.set(Status::NotFound, "Analysis type '"+std::string(ptAnalysis.typeName())+"' not found.");
        s.extend(ptAnalysis.location());
        return nullptr;
    }

    // Create analysis
    auto factory = it->second;
    auto* an = factory(ptAnalysis, circuit, s);
    if (!an) {
        return nullptr;
    }

    // Set analysis parameters based on global circuit context
    RpnEvaluationNetlistContext ctx;
    auto [ok, changed] = an->parameters().setParameters(ptAnalysis.parameters(), circuit.variableEvaluator(), ctx, s);
    if (!ok) {
        delete an;
        return nullptr;
    }

    // Build analysis state repository
    // This is the first allocation so states will be allocated startign at slot 0
    an->allocateAnalysisStateStorage(an->sweepCount());

    return an;
}

bool Analysis::addOutputDescriptors(ErrorConsumer& errors) {
    // Clear old descriptors in all cores
    clearOutputDescriptors();

    // Add sweep variables
    auto nSweeps = sweepCount();
    for(decltype(nSweeps) i=0; i<nSweeps; i++) {
        if (!addCommonOutputDescriptor(OutputDescriptor(OutdSweepvar, ptAnalysis.sweeps()[i].name(), i))) {
            errors.push(CoreAddOutputDescriptor{"sweep variable '"+std::string(ptAnalysis.sweeps()[i].name())+"'"});
            return false;
        }
    }

    // Add core output descriptors
    if (!addCoreOutputDescriptors(errors)) {
        return false;
    }

    // Add saves
    bool strict;

    // Add saves, unknown saves are ignored, known ones are checked for syntax
    strict = false;
    for(auto& save : commonSaves) {
        // Ignore failures, unless strict is true (then push onto the caller's consumer)
        ErrorConsumer saveErrors;
        auto ok = resolveSave(save, strict, strict ? errors : saveErrors);
        // Semantic error in save directive results in ok=false, it is always an error
        // Failure to add a descriptor in strict mode results in ok=false and thus an error
        // Unsupported descriptor type in strict mode results in ok=false and thus error
        // Unsupported save directive is not an error unless in strict mode
        if (strict && !ok) {
            return false;
        }
    }

    // Add default saves if needed (no saves specified)
    // Ignore errors and conflicts
    addDefaultOutputDescriptors(errors);

    return true;
}

bool Analysis::resolveOutputDescriptor(const OutputDescriptor& descr, Output::SourcesList& srcs, bool strict, ErrorConsumer& errors) {
    // Abstract analysis handles only sweep variables
    switch (descr.type) {
        case OutdSweepvar:
            srcs.emplace_back(&sweeper, descr.ndx, descr.name);
            break;
        default:
            DBGCHECK(true, "Unknown output descriptor type.");
            if (strict) {
                errors.push(CoreAddOutputDescriptor{"'"+std::string(descr.name)+"'"});
            }
            return false;
    }
    return true;
}

bool Analysis::updateSweeper(ErrorConsumer& errors) {
    return sweeper.update(advancedSweepIndex, errors);
}

AnalysisCoroutine Analysis::coroutine(Status& s) {
    // Error consumer that wraps Status, used for passing into core functions
    // that should abort analysis immediately on failure
    ErrorConsumer statusWrapper(s);

    // Errors reported by analysis cores are collected on this stack and
    // formatted when a core aborts. 
    // Passed to hot loops. 
    ErrorStack es;
    ErrorConsumer coreErrors(es);

    // Output descriptors are created with analysis
    // Binding must be done here, just before the core analysis is run

    // Store simulator options state
    originalSimOptions.core() = circuit.simulatorOptions().core();

    // Set up initial simulator options for analysis
    IStruct<SimulatorOptions> simOptions;
    simOptions.core() = originalSimOptions.core();

    // Update with options map
    RpnEvaluationNetlistContext ctx;
    if (auto [ok, changed] = simOptions.setParameters(analysisOptions, circuit.variableEvaluator(), ctx, Parameterized::Write::All, s); !ok) {
        s.extend("Failed to set initial options.");
        co_yield AnalysisState::Aborted;
    }
    
    // Clear instance flags: Converged, Bypassed, HasDeviceHistory
    circuit.applyInstanceFlags(
        Instance::Flags::HasDeviceHistory |
        Instance::Flags::OutputConverged |
        Instance::Flags::Bypassed, 
        Instance::NoFlags
    );

    auto& options = circuit.simulatorOptions().core(); 

    // Reset common data
    commons.fromOptions(options); 
    commons.analysis_name = std::string(name_);
    commons.analysis_type = std::string(ptAnalysis.typeName());
    commons.requestForcedBypass = false;
    
    // Build tolerances
    if (!circuit.setStaticTolerances(commons, s)) {
        s.extend("Failed to build static tolerances.");
        co_yield AnalysisState::Aborted;
    }

    // Enumerate natures
    if (!commons.enumerateNatures(s)) {
        s.extend("Failed to enumerate natures.");
        co_yield AnalysisState::Aborted;
    }
    
    // Are we in debug mode
    auto debugMode = options.debugMode();
    if (debugMode && progressReporter) {
        progressReporter->disable();
    }

    // Stop and Finish do not interrupt the NR solver, 
    // nor do they interrupt the OP homotopy algorithms. 
    // They are left to be handled at a higher level (transient analysis). 
    // Abort interrupts immediately the NR solver, or the homotopy algorithm.

    auto sweepDebug = circuit.simulatorOptions().core().sweep_debug;

    // Skip this step to avoid wasting time
    // Mark as started
    // co_yield AnalysisState::Ready;

    // Before analysis is called we call elaborateChanges() which calls
    // 1) preMapping() to determine if analysis needs matrix entries
    // 2) populateStructures() to add them if needed

    // Do we have sweep(s)
    if (ptAnalysis.sweeps().size()>0) {
        // Sweep required

        if (progressReporter && !debugMode) {
            progressReporter->setValueFormat(ProgressReporter::ValueFormat::Fixed, 0);
            progressReporter->setValueDecoration("point# ", "");
            sweeper.install(progressReporter);
        }
        
        if (sweepDebug>0) {
            Simulator::dbg() << "Starting sweep, analysis '" << std::string(name_) << "'.\n";
        }

        // Setup sweeper
        if (!sweeper.setup(statusWrapper)) {
            s.extend("Failed to set up sweep for analysis '"+std::string(name_)+"'.");
            co_yield AnalysisState::Aborted;
        }

        // Bind sweeper to actual parameters and options
        if (!sweeper.bind(circuit, simOptions, statusWrapper)) {
            s.extend("Failed to bind sweep parameters.");
            co_yield AnalysisState::Aborted;
        }

        // Collect current values so we can restore them later
        if (!sweeper.storeState(statusWrapper)) {
            s.extend("Failed to store initial circuit state.");
            co_yield AnalysisState::Aborted;
        }
        
        // Now we can be sure that the pre-sweep parameter values are stored
        preSweepValuesStored = true;
        
        // Reset sweeper
        sweeper.reset();

        // Variable indicating that the outputs are bound
        bool outputsBound = false;

        // Main sweep loop
        bool haveStoredState = false;
        // Initially the outermost sweep index increases
        advancedSweepIndex = 0;
        bool exitSweepLoop = false;
        do {
            if (sweepDebug>0) {
                Simulator::dbg() << "Sweep point: " << sweeper.progress() << ".\n";
            }

            // Indicate we have a new sweep point
            if (options.sweep_pointmarker) {
                co_yield AnalysisState::SweepPoint;
            }

            // Set current sweep point
            auto [ok, hierarchyChanged, needsCoreRebuild] = circuit.elaborateChanges(
                commons, 
                &sweeper, ParameterSweeper::WriteValues::Sweep, 
                this, &simOptions, 
                &analysisOptions, 
                // TODO: for now ignore devReq and Abort, Finish, Stop
                nullptr, 
                s
            );
            if (!ok) {
                s.extend("Failed to set circuit state.");
                co_yield AnalysisState::Aborted;
            }

            // Need to re-bind sweeper if hierarchy changed
            if (hierarchyChanged) {
                if (!sweeper.bind(circuit, simOptions, statusWrapper)) {
                    s.extend("Failed to re-bind sweep parameters.");
                    co_yield AnalysisState::Aborted;
                }
            }
            
            // Reset hidden state
            if (circuit.checkFlags(Circuit::Flags::HiddenState) && (
                    (sweepHiddenStateResetPolicy==SweepHiddenStateResetPolicy::ResetAtPoint) ||
                    (
                        sweepHiddenStateResetPolicy==SweepHiddenStateResetPolicy::ResetAtInnermostSweep &&
                        sweeper.firstInnermostPoint()
                    ) ||
                    (
                        sweepHiddenStateResetPolicy==SweepHiddenStateResetPolicy::ResetAtOutermostSweep &&
                        sweeper.firstPoint()
                    )
                )
            ) {
                // TODO: handle devReq (Abort, Finish, Stop) requested by analog initial
                if (!circuit.reset(commons, nullptr, s)) {
                    s.extend("Hidden state reset failed.");
                    co_yield AnalysisState::Aborted;
                }
            }
            
            // Do not allow analysis to use forced bypass by default
            commons.allowContinueStateBypass = false;

            // If outputs not bound yet or core needs rebuilding, bind them to actual quantities
            bool systemChanged = false;
            if (!outputsBound || needsCoreRebuild) {
                if (sweepDebug>1) {
                    Simulator::dbg() << "Rebuilding analysis internals and invalidating stored analysis states.\n";
                }

                // Only the first time (while outputsBound=false)
                if (!outputsBound) {
                    if (!addOutputDescriptors(statusWrapper)) {
                        s.extend("Failed to construct list of outputs.");
                        co_yield AnalysisState::Aborted;
                    }
                }
                
                // Rebuild core
                if (!rebuildCores(statusWrapper)) {
                    s.extend("Failed to rebuild analysis structures.");
                    co_yield AnalysisState::Aborted;
                }

                // Every time core needs rebuild, rebind outputs
                bool strict = (!outputsBound && circuit.simulatorOptions().core().strictsave>0) ||
                              (outputsBound && circuit.simulatorOptions().core().strictsave>1);
                
                // Bind outputs
                if (!resolveOutputDescriptors(strict, statusWrapper)) {
                    s.extend("Failed to bind analysis outputs.");
                    co_yield AnalysisState::Aborted;
                }
                
                outputsBound = true;
                systemChanged = true;

                // After core rebuild device history is invalidated
                circuit.applyInstanceFlags(
                    Instance::Flags::HasDeviceHistory |
                    Instance::Flags::OutputConverged |
                    Instance::Flags::Bypassed, 
                    Instance::NoFlags
                );

                // Core rebuild makes all stored states incoherent with current topology
                for(decltype(sweepCount()) i=0; i<sweepCount(); i++) {
                    makeStateIncoherent(i);
                }
            } else {
                // If there was no topology change or core rebuild
                // and this is not the first point of the innermost sweep 
                // we allow the analysis to force the bypass of the first NR iteration
                // because the circuit state is the same as after the last computed 
                // NR iteration. The analysis decides on its own 
                // if it is going to force the bypass or not. Operating point 
                // analysis and all small-signal analyses allow the bypass
                // if ordinary continue mode is used. 
                if (sweeper.innermostSweepPosition()>0 && sweeper.continuation(sweeper.count()-1)) {
                    commons.allowContinueStateBypass = (options.nr_contbypass!=0);
                }
            }
            
            // Initialize outputs (core needs to be rebuilt for this)
            if (!outputInitialized) {
                if (!initializeOutputs(statusWrapper)) {
                    s.extend("Failed to initialize results output.");
                    co_yield AnalysisState::Aborted;
                }
                outputInitialized = true;
            }

            // Set initial/final step gating
            bool initialGate = false;
            auto finalGate = AnalysisCore::FinalStepGate::No;
            if (sweepHiddenStateResetPolicy==SweepHiddenStateResetPolicy::ResetAtPoint) {
                initialGate = true;
                finalGate = AnalysisCore::FinalStepGate::Yes;
            } else if (sweepHiddenStateResetPolicy==SweepHiddenStateResetPolicy::ResetAtInnermostSweep) {
                if (sweeper.innermostSweepPosition()==0) {
                    initialGate = true;
                }
                if (sweeper.lastInnermostPoint()) {
                    finalGate = AnalysisCore::FinalStepGate::Yes;
                } else {
                    finalGate = AnalysisCore::FinalStepGate::OnFinish;
                }
            } else {
                // SweepHiddenStateResetPolicy::ResetAtOutermostSweep
                if (sweeper.firstPoint()) {
                    initialGate = true;
                }
                if (sweeper.lastPoint()) {
                    finalGate = AnalysisCore::FinalStepGate::Yes;
                } else {
                    finalGate = AnalysisCore::FinalStepGate::OnFinish;
                }
            }
            initialFinalGate(initialGate, finalGate);
            
            // Restore analysis state of the sweep whose index increased 
            // during the last call to advance()
            // We do a restore even after system change because the names of solution components 
            // are stored with the state. 
            // This makes a remap of the old solution to the new system possible. 
            bool restoredState = false;
            restoredState = restoreState(advancedSweepIndex);
            
            if (sweepDebug>1) {
                Simulator::dbg() << "Invoking analysis" << (restoredState ? " in continuation mode" : "") << ".\n"; 
            }

            // Do pre-analysis computations
            if (!circuit.preAnalysis(s)) {
                s.extend("Pre-analysis computations failed.");
                co_yield AnalysisState::Aborted;
            }

            // Clear core errors before run
            coreErrors.clear();

            // Create coroutine, continue mode on if state has been restored
            auto cc = coreCoroutine(restoredState, coreErrors);
            bool stopBeforeNextPoint = false;
            while (!cc.done()) {
                bool exitCoreLoop = false;
                auto state = cc.resume();
                switch (state) {
                    case CoreState::Aborted:
                        // Aborting a core aborts the analysis (and sweep)
                        s.set(Status::Analysis, coreErrors.format());
                        s.extend("Analysis '"+std::string(name_)+"' aborted.");
                        s.extend("Sweep aborted @ "+sweeper.progress()+".");
                        co_yield AnalysisState::Aborted;
                        break;
                    case CoreState::Finished:
                        // Core invoked $finish, check finish policy
                        if (sweepFinishPolicy==SweepFinishPolicy::FinishOutermostSweep) {
                            // Finish sweep
                            exitSweepLoop = true;
                            if (sweepDebug>1) {
                                Simulator::dbg() << "Analysis '"+std::string(name_)+"' - finish requested.\n";
                                Simulator::dbg() << "Finishing sweep @ "+sweeper.progress()+".\n";
                            }
                        } else if (sweepFinishPolicy==SweepFinishPolicy::FinishInnermostSweep) {
                            // Exit innermost sweep
                            auto skipped = sweeper.advanceToLastInnermostPoint();
                            if (sweepDebug>1) {
                                Simulator::dbg() << "Analysis '"+std::string(name_)+"' - finish requested.\n";
                                Simulator::dbg() << "Ending innermost sweep, skipping "+std::to_string(skipped)+" point(s).\n";
                            }
                        } else {
                            // SweepFinishPolicy::AdvanceToNextPoint
                            // Do nothing
                        }
                        // Exit the core loop (stop running the core)
                        exitCoreLoop = true;
                        break;
                    case CoreState::Stopped:
                        // Core invoked $stop, check resume policy
                        if (sweepStopPolicy==SweepStopPolicy::StopBeforeNextPoint) {
                            // Stop once this sweep point is complete
                            stopBeforeNextPoint = true;
                        } else {
                            // Stop in the middle of analysis (SweepStopPolicy::StopBeforeNextPoint)
                            if (sweepDebug>1) {
                                Simulator::dbg() << "Analysis '"+std::string(name_)+"' - stop requested.\n";
                                Simulator::dbg() << "Stopping sweep @ "+sweeper.progress()+".\n";
                            }
                            co_yield AnalysisState::Stopped;
                            // Continue on resume
                        }
                        break;
                    default:
                        // Any other state we don't know aborts the analysis
                        s.set(Status::AbortRequested, "Yielded value not supported. Aborting analysis '"+std::string(name_)+"'.");
                        co_yield AnalysisState::Aborted;
                        break;
                }
                if (exitCoreLoop) {
                    break;
                }
            }

            if (stopBeforeNextPoint) {
                if (sweepDebug>1) {
                    Simulator::dbg() << "Analysis '"+std::string(name_)+"' - stop requested.\n";
                    Simulator::dbg() << "Stopping before next sweep point @ "+sweeper.progress()+".\n";
                }
                co_yield AnalysisState::Stopped;
                // Continue on resume
            }

            // Advance sweeper
            bool finished;
            std::tie(finished, advancedSweepIndex) = sweeper.advance();
            if (finished) {
                if (sweepDebug>0) {
                    Simulator::dbg() << "Sweep finished.\n";
                }
                break;
            }

            // If we don't have stored state, initialize states of all sweeps (start with sweep 0)
            // otherwise store state of the sweep whose index has been advanced and all its inner sweeps
            auto updateStatesFrom = advancedSweepIndex;
            if (!haveStoredState) {
                updateStatesFrom = 0;
                haveStoredState = true;
            }

            // Update stored analysis state for the sweep that advanced its index and all its inner sweeps
            // Store state only if continuation is used for that particular sweep
            for(auto i=updateStatesFrom; i<sweepCount(); i++) {
                if (sweeper.continuation(i)) {
                    if (sweepDebug>1) {
                        Simulator::dbg() << "Updating analysis state for sweep level " << (i+1) << ".\n";
                    }
                    storeState(i);
                }
            }
        } while (!exitSweepLoop);
    } else {
        // No sweep
        advancedSweepIndex = 0;

        if (progressReporter && !debugMode) {
            analysisCore().install(progressReporter);
        }
        
        // Indicate we have a new sweep point
        if (options.sweep_pointmarker) {
            co_yield AnalysisState::SweepPoint;
        }
        
        // Set analysis options
        auto [ok, hierarchyChanged, needsCoreRebuild] = circuit.elaborateChanges(
            commons, 
            nullptr, ParameterSweeper::WriteValues::Sweep, 
            this, &simOptions, 
            &analysisOptions, 
            // TODO: for now ignore devReq and Abort, Finish, Stop
            nullptr, 
            s
        );
        if (!ok) {
            s.extend("Failed to set circuit state.");
            co_yield AnalysisState::Aborted;
        }

        // Initialize and reset hidden state before analysis
        // TODO: handle devReq (Abort, Finish, Stop) requested by analog initial
        if (circuit.checkFlags(Circuit::Flags::HiddenState) && !circuit.reset(commons, nullptr, s)) {
            s.extend("Hidden state reset failed.");
            co_yield AnalysisState::Aborted;
        }
        
        // Do not allow analysis to use forced bypass
        commons.allowContinueStateBypass = false;

        // Create list of output descriptors
        ok = addOutputDescriptors(statusWrapper);
        if (!ok) {
            s.extend("Failed to construct list of outputs.");
            co_yield AnalysisState::Aborted;
        }
        
        // This happens only once per analysis run so treat it as first binding
        bool strict = circuit.simulatorOptions().core().strictsave>0;
        
        // Rebuild core structures for simulation (always, because there is only one core run)
        ok = rebuildCores(statusWrapper);
        if (!ok) {
            s.extend("Failed to rebuild analysis structures.");
            co_yield AnalysisState::Aborted;
        }
        // After core rebuild device history is invalidated
        circuit.applyInstanceFlags(
            Instance::Flags::HasDeviceHistory |
            Instance::Flags::OutputConverged |
            Instance::Flags::Bypassed, 
            Instance::NoFlags
        );
        
        // Bind outputs
        ok = resolveOutputDescriptors(strict, statusWrapper);
        if (!ok) {
            s.extend("Failed to bind analysis outputs.");
            co_yield AnalysisState::Aborted;
        }

        // Initialize outputs
        outputInitialized = initializeOutputs(statusWrapper);
        if (!outputInitialized) {
            s.extend("Failed to initialize results output.");
            co_yield AnalysisState::Aborted;
        }

        // Do pre-analysis computations
        bool preAnalysisOk = false;
        if (outputInitialized) {
            preAnalysisOk =  circuit.preAnalysis(s);
            if (!preAnalysisOk) {
                s.extend("Pre-analysis computations failed.");
                co_yield AnalysisState::Aborted;
            }
        }
            
        // Run core simulation, dump results
        if (outputInitialized && preAnalysisOk) {
            // Clear core errors before run
            coreErrors.clear();

            // Single step is both initial and final
            initialFinalGate(true, AnalysisCore::FinalStepGate::Yes);
            
            // Create coroutine, continue mode off
            auto cc = coreCoroutine(false, coreErrors);
            while (!cc.done()) {
                auto state = cc.resume();
                switch (state) {
                    case CoreState::Aborted:
                        s.set(Status::Analysis, coreErrors.format());
                        s.extend("Analysis '"+std::string(name_)+"' aborted.");
                        co_yield AnalysisState::Aborted;
                        co_return;
                        break;
                    case CoreState::Finished:
                        if (sweepDebug>1) {
                            Simulator::dbg() << "Analysis '"+std::string(name_)+"' - finish requested.\n";
                        }
                        // THis is not a swept analysis - if core finishes, so does the analysis
                        co_yield AnalysisState::Finished;
                        co_return;
                        break;
                    case CoreState::Stopped:
                        if (sweepDebug>1) {
                            Simulator::dbg() << "Analysis '"+std::string(name_)+"' - stop requested.\n";
                        }
                        co_yield AnalysisState::Stopped;
                        break;
                    default:
                        s.set(Status::AbortRequested, "Yielded value not supported. Aborting analysis.");
                        co_yield AnalysisState::Aborted;
                        co_return;
                        break;
                }
            }
        }
    }
}

bool Analysis::start(Status& s) {
    // Do we have a coroutine that is running? 
    // A finished coroutine can be restarted. 
    if (coroutine_.isValid()) {
        // Cannot restart an already started analysis
        s.set(Status::AbortRequested, "Analysis is running. Cannot restart it.");
        return false;
    }
    coroutine_ = coroutine(s);
    
    // No pre-sweep values stored
    preSweepValuesStored = false;

    // Output is not initialized
    outputInitialized = false;

    // Last coroutine state
    lastCoroutineState = AnalysisState::Uninitilized;

    return true;
}

AnalysisState Analysis::resume() {
    // Resuming a coroutine that is not valid or already done is a usage error
    // (resuming a finished coroutine is undefined behavior). Fail loudly.
    if (!coroutine_.isValid() || coroutine_.done()) {
        throw std::runtime_error("resume() called on an invalid or finished analysis coroutine.");
    }
    lastCoroutineState = coroutine_.resume();
    return lastCoroutineState;
}

bool Analysis::finish(Status& s) {
    bool ok = true;
    if (!coroutine_.isValid()) {
        s.set(Status::AbortRequested, "Analysis is not running.");
        return false;
    }

    // Cleanup old files in case analysis was aborted
    if (lastCoroutineState==AnalysisState::Aborted) {
        // Delete output files, even if outputs were not initialized
        auto strictoutput = circuit.simulatorOptions().core().strictoutput;
        if (strictoutput>=1) {
            ErrorConsumer ec(s);
            deleteOutputs(ec);
        }
        ok = false;
    } else {
        // Finalize output files
        if (outputInitialized) {
            ErrorConsumer ec(s);
            ok = finalizeOutputs(ec);
            if (!ok) {
                s.extend("Failed to finalize results output.");
            }
        }
    }
    
    // Restore original parameter values (if stored), ignore Abort, Finish, Stop requests
    if (preSweepValuesStored) {
        Status tmps;
        auto sptr = ptAnalysis.sweeps().size()>0 ? &sweeper : nullptr;
        auto [okElaborate, hierarchyChanged, needsCoreRebuild] = circuit.elaborateChanges(
            commons, 
            sptr, ParameterSweeper::WriteValues::StoredState, 
            this, &originalSimOptions, 
            &analysisOptions, 
            nullptr, 
            tmps
        );
        if (!okElaborate) {
            s.extend(tmps.message());
            s.extend("Failed to restore initial circuit state.");
            ok = false;
        }
    }

    // Clear coroutine
    coroutine_ = AnalysisCoroutine();
    return ok;
}

std::tuple<bool, bool> Analysis::run(Status& s) {
    if (!start(s)) {
        return std::make_tuple(false, false);
    }
    bool ok = true;
    bool can_resume = false;
    while (true) {
        if (coroutine_.done()) {
            // Coroutine reached its end - normal completion, finalize outputs
            ok = finish(s);
            break;
        }
        auto state = resume();
        if (state==AnalysisState::Aborted) {
            // Aborting analysis
            // Do not collect Status in finish() to avoid overwriting what resume() has put there
            finish();
            ok = false;
            break;
        } else if (state==AnalysisState::Finished) {
            // Finish requested - end the analysis, finalize outputs
            ok = finish(s);
            break;
        } else if (state==AnalysisState::Stopped) {
            // Stop requested - exit run loop, signal that we can resume
            ok = true;
            can_resume = true;
            break;
        }
    }
    return std::make_tuple(ok, can_resume);
}

std::tuple<bool, bool> Analysis::updateParameterExpressions(Status& s) {
    RpnEvaluationNetlistContext ctx;
    return parameters().setParameters(ptAnalysis.parameters().expressions(), circuit.variableEvaluator(), ctx, s);
}

void Analysis::dump(std::ostream& os) const {
    os << "Analysis " << std::string(name());
    os << "\n"; 

    os << "  Simulator options:" << "\n";
    analysisOptions.dump(4, os);
    auto& params = parameters();
    if (params.parameterCount()>0) {
        os << "\n";
        os << "  Analysis parameters:" << "\n";
        params.dump(os, "    ");
    }
    os << "\n";
}

}
