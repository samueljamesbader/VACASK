#ifndef __ANALYSIS_DEFINED
#define __ANALYSIS_DEFINED

#include <unordered_map>
#include "core.h"
#include "circuit.h"
#include "parameterized.h"
#include "parseroutput.h"
#include "output.h"
#include "coresweep.h"
#include "generator.h"
#include "progress.h"
#include "common.h"

namespace NAMESPACE {

// Save-directive errors shared by all analysis drivers.
ERRORCLASS(AnUnsupportedSaveDirective)
    Loc location;
    AnUnsupportedSaveDirective(Loc location) : location(location) {}
    std::string format() const { return "Analysis does not support save directive.\n" + location.toString(); }
END_ERRORCLASS(AnUnsupportedSaveDirective);

ERRORCLASS(AnSaveDirectiveLocation)
    Loc location;
    AnSaveDirectiveLocation(Loc location) : location(location) {}
    std::string format() const { return location.toString(); }
END_ERRORCLASS(AnSaveDirectiveLocation);

// TODO: name_ -> prefixedName_ in output init/finalize/delete in all analyses in other branches

// Default value is Uninitialized
enum class AnalysisState { Uninitilized=0, Aborted, Stopped, Finished, SweepPoint };

// Analysis coroutine type
typedef Generator<AnalysisState> AnalysisCoroutine;

// OP analysis
//   abort  - aborts analysis, -> Aborted
//   stop   - ignored, run to end, -> Stopped
//   finish - ignored, run to end, -> Finished
// Swept OP analysis
//   abort  - abort analysis, -> Aborted, abort sweep
//   stop   - ignored, run to end, -> Stopped, sweep paused
//   finish - ignored, run to end, -> Finished, sweep finishes
// Tran analysis
//   abort  - aborts analysis, -> Aborted
//   stop   - pauses analysis, -> Stopped
//   finish - finishes analysis, -> Finished
// Swept tran analysis
//   abort  - aborts analysis, -> Aborted, abort sweep
//   stop   - pauses analysis, -> Stopped, sweep also stopped
//   finish - finishes analysis, -> Finished, sweep moves to next point
// Other analyses
//   abort  - aborts analysis, -> Aborted
//   stop   - ignored, run to end, -> Stopped
//   finish - ignored, run to end, -> Finished
// Swept other analyses
//   abort  - aborts analysis, -> Aborted, abort sweep
//   stop   - ignored, run to end, -> Stopped, sweep paused
//   finish - ignored, run to end, -> Finished, sweep finishes

// Sweep policy on
//   Abort
//   - no policy for now, abort sweep
//   Finished
//   - stop sweep
//   - resume next point
//   Stopped 
//   - Stop, allow analysis resume
//   - Stop, move to next point
// Set in analysis. 

// Generic analysis
class Analysis : public OutputDescriptorResolver {
public:
    // CoreStatus::Stopped always stops sweep, policy determines where it stops
    enum class SweepStopPolicy { 
        StopInAnalysis,     // Stop in analysis where $stop was called
        StopBeforeNextPoint // Stop before the nextsweep point
    };
    // CoreStatus::Finished always finishes swept analysis, policy determines how sweep handles it
    enum class SweepFinishPolicy { 
        FinishOutermostSweep, // Finishes sweep
        FinishInnermostSweep, // Finishes innermost sweep
        AdvanceToNextPoint    // Advances to next point
    };
    // Hidden state reset policy, also policy for running initial/final step
    // Initial/final step are run at beginning/end of each point/innermost sweep/outermost sweep
    enum class SweepHiddenStateResetPolicy {
        ResetAtPoint,          // Reset at each sweep point
        ResetAtInnermostSweep, // Reset at the beginning of each innermost sweep
        ResetAtOutermostSweep  // Reset at the beginning of each outermost sweep
    };

    typedef Analysis* (*AnalysisFactory)(PTAnalysis& ptAnalysis, Circuit& circuit, Status& s);

    Analysis(const std::string& name, Circuit& circuit, PTAnalysis& ptAnalysis);
    virtual ~Analysis() = default;

    Analysis           (const Analysis&)  = delete;
    Analysis           (      Analysis&&) = delete;
    Analysis& operator=(const Analysis&)  = delete;
    Analysis& operator=(      Analysis&&) = delete;

    Id name() const { return name_; };

    void setFileNamePrefix(const std::string& pfx);

    // Inherited from OutputDescriptorResolver, overide it
    // Converts an output descriptor to output source and stores it in the given output sources list
    // This handles output descriptors that are not specific for an analysis core, 
    // i.e. it is called by a core when resolving a descriptor is delegated to the analysis
    virtual bool resolveOutputDescriptor(const OutputDescriptor& descr, Output::SourcesList& srcs, bool strict, ErrorConsumer& errors) override;

    // Sweep API
    size_t sweepCount() const { return ptAnalysis.sweeps().size(); };
    bool updateSweeper(ErrorConsumer& errors);
    
    // Add save from PTSave
    Analysis& add(const PTSave& p) & {
        commonSaves.push_back(p);
        return *this;
    };

    // Add save from PTSaves
    Analysis& add(const PTSaves& s) & {
        for(auto& it : s.saves()) {
            add(it);
        }
        return *this;
    };

    // Add parameters from PTParameters
    Analysis& add(const PTParameters& p) & {
        analysisOptions.add(p);
        return *this;
    };

    // Add parameters from PTParameters, take ownership
    Analysis& add(PTParameters&& p) {
        analysisOptions.add(std::move(p));
        return *this;
    }

    // Add parameters from PTParameterMap
    Analysis& add(const PTParameterMap& p) {
        analysisOptions.add(p);
        return *this;
    }

    // Add progress reporter
    Analysis& add(ProgressReporter* p) { progressReporter = p; return *this; }

    // Analysis core
    virtual AnalysisCore& analysisCore() = 0;

    // Analysis coroutine
    AnalysisCoroutine coroutine(Status& s=Status::ignore);

    // Create coroutine
    bool start(Status& s=Status::ignore);

    // Is it running
    bool isRunning() { return coroutine_.isValid() && !coroutine_.done(); }; 

    // Resume coroutine, status is returned in the variable passed to start()
    AnalysisState resume();

    // Finish coroutine
    bool finish(Status& s=Status::ignore);

    // Create coroutine, run it until it completes, aborts, or finishes
    // Returns ok, can_resume
    std::tuple<bool, bool> run(Status& s=Status::ignore);

    static bool registerFactory(Id name, AnalysisFactory factory);

    static Analysis* create(
        PTAnalysis& ptAnalysis, 
        Circuit& circuit, Status& s=Status::ignore
    );

    virtual Parameterized& parameters() = 0; 
    virtual const Parameterized& parameters() const = 0; 

    // Updates analysis parameters that are defined as expressions
    // Return value: ok, changed
    std::tuple<bool, bool> updateParameterExpressions(Status& s=Status::ignore); 

    // Mechanism for adding entries to sparsity map and states vector
    // (part of setSweepState() and setAnalysisOptions())
    // used by analyses (and their cores)
    // 
    // 1) check if entries are needed 
    //    sparsity map is pre-filled by circuit elaborate() and/or previous analysis run
    //    Return value: ok, need mapping
    virtual std::tuple<bool, bool> preMapping(ErrorConsumer& errors) { return std::make_tuple(true, false); };

    // 2) fill sparsity map and states vector with entries specific to analysis
    virtual bool populateStructures(ErrorConsumer& errors) { return true; };
    
    virtual void dump(std::ostream& os) const;

protected:
    std::string name_;
    std::string prefixedName_;
    Circuit& circuit;
    CommonData commons;
    ParameterSweeper sweeper;
    IStruct<SimulatorOptions> originalSimOptions;
    PTAnalysis& ptAnalysis;
    SweepStopPolicy sweepStopPolicy {SweepStopPolicy::StopInAnalysis};
    SweepFinishPolicy sweepFinishPolicy {SweepFinishPolicy::AdvanceToNextPoint};
    SweepHiddenStateResetPolicy sweepHiddenStateResetPolicy {SweepHiddenStateResetPolicy::ResetAtPoint};
    
    // Analysis::run() steps:

    // Call Sweeper::bind() 
    
    // Call Sweeper::storeState() before sweep starts to store circuit state

    // Call setSweepState() once per sweep point to set parameters
    // If not sweeping, call setAnalysisOptions()

    // Adds and optionally checks output descriptors (if strictsave simulator option is set)
    // Called by toplevel analysis function (an.cpp) when setting data sources 
    // before analysis is run.  
    // - clears all output descriptors by calling clearOutputDescriptors()
    // - adds common output descriptors (save variables) by calling addOutputDescriptors()
    // - adds core output descriptors (for time, frequency) by calling addCoreOutputDescriptors()
    // - interprets save directives by calling resolveSave()
    // - adds default output descriptors to cores if saves produce no output descriptors
    //   by calling addDefaultOutputDescriptors()
    bool addOutputDescriptors(ErrorConsumer& errors);

    // Clears all output descriptors
    // Called by addOutputDescriptors() before output descriptors are added. 
    // Calls clearOutputDescriptors() method of all analysis cores. 
    virtual void clearOutputDescriptors() = 0;
    
    // Adds an output descriptor that is common to all analysis cores (e.g. sweep variables)
    // Called by toplevel analysis function (an.cpp) when setting up sweep variable output. 
    // Calls addOutputDescriptor() method of all analysis cores. 
    virtual bool addCommonOutputDescriptor(const OutputDescriptor& desc) = 0; 

    // Adds core output descriptors of analysis cores (e.g. time, frequency). 
    // Called by addOutputDescriptors() before save directives are interpreted. 
    // Calls addCoreOutputDescriptors() method of all analysis cores. 
    virtual bool addCoreOutputDescriptors(ErrorConsumer& errors) = 0;

    // Resolves a save directive into one or more output descriptors and
    // stores them in output descriptor lists of analysis cores 
    // Called by addOutputDescriptors() when interpreting a save directive. 
    // Reimplemented by each analysis so that the dispatch of saves to cores 
    // can be customized. 
    virtual bool resolveSave(const PTSave& save, bool verify, ErrorConsumer& errors) = 0;

    // Adds default output descriptors to cores for which save directives 
    // produced no output descriptors. 
    // Called by addOutputDescriptors() after all save directives were interpreted. 
    // Calls addDefaultOutputDescriptors() method of all analysis cores. 
    virtual bool addDefaultOutputDescriptors(ErrorConsumer& errors) = 0;
    
    // Resolve output descriptors of all analysis cores
    // Called by toplevel analysis function (an.cpp) when setting data sources 
    // before analysis is run.  
    // Calls resolveOutputDescriptors() method of all analysis cores. 
    virtual bool resolveOutputDescriptors(bool strict, ErrorConsumer& errors) = 0;

    // Rebuild internal structures
    virtual bool rebuildCores(ErrorConsumer& errors) = 0;

    // Initialize core output (once per sweep run)
    virtual bool initializeOutputs(ErrorConsumer& errors) = 0;

    // Enable/disable initial/final step, does nothing by default
    virtual void initialFinalGate(bool initialEnabled, AnalysisCore::FinalStepGate finalPolicy) {};
    
    // Call Sweeper::restoreState() after initializeOutputs() if a sweep wraparound happened

    // Create main core's coroutine
    virtual CoreCoroutine coreCoroutine(bool continuePrevious, ErrorConsumer& errors) = 0;

    // Call Sweeper::advance() after core coroutine finishes

    // Call Sweeper::storeState()

    // Finalize core output (once per sweep run)
    virtual bool finalizeOutputs(ErrorConsumer& errors) = 0;

    // Delete output files 
    // Called after analysis fails if strictoutput options is set
    virtual bool deleteOutputs(ErrorConsumer& errors) = 0;

    // Call setSweepState() after finalizeOtuputs() and deleteOutputs() to restore circuit state
    // If not sweeping, call setAnalysisOptions() 

    // Analysis state repository size/resize
    // Used for homotopy and sweeps
    virtual size_t analysisStateStorageSize() const { return 0; };
    virtual size_t allocateAnalysisStateStorage(size_t n=0) { return 0; };
    void deallocateAnalysisStateStorage(size_t n=0) {};
    
    // Store analysis state in internal repository 
    // Used for homotopy and sweeps
    // storeDetails=false does not store the names of the results. 
    // It is used by homotopy algorithms to rapidly store/restore state. 
    virtual bool storeState(size_t ndx, bool storeDetails=true) { return true; };

    // Restore analysis state from internal repository 
    // Used for homotopy and sweeps
    virtual bool restoreState(size_t ndx) { return true; };

    // Make analysis state incoherent with current topology
    // Used for homotopy and sweeps
    // In OP analysis sweeps this forces the use of nodesets 
    // instead of previous solution. 
    virtual void makeStateIncoherent(size_t ndx) {};

    // Stores references/values of options values/expressions
    PTParameterMap analysisOptions;

private:
    AnalysisCoroutine coroutine_;
    AnalysisState lastCoroutineState;
    
    // Variable indicating that parameter values before sweep were stored
    bool preSweepValuesStored;

    // Varible indicating that the output is initialized
    bool outputInitialized;

    static std::unordered_map<Id,AnalysisFactory>& getRegistry() {
        static std::unordered_map<Id,AnalysisFactory> factoryMap;
        return factoryMap;
    };
    std::vector<PTSave> commonSaves;
    Int advancedSweepIndex;

    ProgressReporter* progressReporter;
};

}

#endif
