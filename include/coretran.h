#ifndef __ANCORETRAN_DEFINED
#define __ANCORETRAN_DEFINED

#include <random>
#include <memory>
#include "circuit.h"
#include "core.h"
#include "cscmatrix.h"
#include "output.h"
#include "outrawfile.h"
#include "flags.h"
#include "coreop.h"
#include "coretrannr.h"
#include "coretrancoef.h"
#include "tdnblock.h"
#include "common.h"


namespace NAMESPACE {

// Circuit equations
//              d
//   f(x(t)) + ---- q(x(t)) = 0 
//              dt
// 
//   x(t) .. unknowns
//   f(x) .. resistive residual
//   q(x) .. reactive residual

// Large signal time-domain analysis. 
// icmode="op"  computes the point at t=0 using operating point analysis
//              where initial conditions are forced
// icmode="uic" tries to compute the initial states of reactive components 
//              from the given initial condition and does not perform 
//              operating point analysis. It is equivalent to classic SPICE3 
//              uic transient analysis. 
// 
// See coreop.h on how to specify nodesets. 
// 
// Initial conditions are specified with the same format as nodesets. 

typedef struct TranParameters {
    OperatingPointParameters opParams;
    Real step {0.0};        // Initial timestep, if 0 a default is used
    Real stop {0.0};        // Time up to which the circuit is to be simulated
    Real start {0.0};       // Time at which the results start being recorded
    Real maxstep {0.0};     // Maximal timestep (optional)
    Id icmode {Id()};       // op=op with ic forces, uic=spice uic
    Value ic {Value("")};   // String specifying stored solution slot or
                            // list specifying initial conditions
                            // for transient analysis
    Int noiseseed {0};      // seed for noise generators
    Real noisescale {1.0};  // scaling factor for noise generators
    Real noisefmax {0};     // maximum frequency for transient noise 
                            // 0 = disable transient noise
    Real noisefmin {0};     // minimum frequency for transient noise
                            // If noisefmin=0 uses noisefmax/1e3. 
                            // If noisefmax!=0 should be <noisefmax.
    Id noisemode {};        // Noise mode (ZOH by default)
    Int oversample {6};     // oversampling factor, 6 by default
                            // The timestep is limited to 0.5/(oversample*noisefmax).
    Real rampfrac {0.1};    // ZOH noise sample transition time as a fraction of the sample time
                            // 0 .. abrupt step, 1 .. linear interpolation between samples
    Int noisebreak {0};     // Gate noise breakpoint injection in ZOH mode, off by default
    String store {""};      // name of stored solution slot to write transient solution to
    // Nodeset parameter of the operating point core is also exposed. 

    Int write {1};          // Write the results to a file
    
    Int evalnoise {0};      // Internal, not exposed to the user
    
    TranParameters();
} TranParameters;

SIMPLE_ERRORCLASS(TranIcType, "Initial conditions must be a list or a string.");

SIMPLE_ERRORCLASS(TranIcPreprocessFailed, "Failed to preprocess initial conditions.");

// Wraps the Status message from Circuit::createJacobianEntry() when adding the
// extra-diagonal sparsity entry for an initial-condition delta force fails.
ERRORCLASS(TranIcEntryError)
    std::string message;
    TranIcEntryError(std::string message) : message(std::move(message)) {}
    std::string format() const { return "Failed to add matrix entry for an initial-condition delta force.\n" + message; }
END_ERRORCLASS(TranIcEntryError);

SIMPLE_ERRORCLASS(TranNrRebuildFailed, "Failed to rebuild internal structures of nonlinear solver.");

SIMPLE_ERRORCLASS(TranEvalAndLoadFailed, "Initial state evaluation failed.");

SIMPLE_ERRORCLASS(TranFinalEvaluationFailed, "Final step evaluation failed.");

SIMPLE_ERRORCLASS(TranOperatingPointFailed, "Operating point analysis failed.");

SIMPLE_ERRORCLASS(TranTstopNegative, "Transient stop time must not be negative.");

SIMPLE_ERRORCLASS(TranTstartAfterStop, "Transient recording start time is after stop time.");

SIMPLE_ERRORCLASS(TranMaxstepNegative, "Transient maximal step time must not be negative.");

ERRORCLASS(TranMethodUnknown)
    Id method;
    TranMethodUnknown(Id method) : method(method) {}
    std::string format() const { return "Unknown integration method '" + std::string(method) + "'."; }
END_ERRORCLASS(TranMethodUnknown);

SIMPLE_ERRORCLASS(TranNoiseModeUnknown, "Unknown transient noise mode.");

SIMPLE_ERRORCLASS(TranNoisefmaxNegative, "Transient noisefmax must not be negative.");

SIMPLE_ERRORCLASS(TranOversampleTooSmall, "Transient oversample must be >=1.");

SIMPLE_ERRORCLASS(TranRampfracOutOfRange, "Transient rampfrac must be in the range 0..1.");

SIMPLE_ERRORCLASS(TranNoisefminTooHigh, "Transient noisefmin must be below noisefmax.");

SIMPLE_ERRORCLASS(TranNoiseRowsExceeded, "Too many transient noise generator rows.");

SIMPLE_ERRORCLASS(TranIcModeUnknown, "Unknown initial conditions mode.");

SIMPLE_ERRORCLASS(TranPredictorFailed, "Failed to compute predictor coefficients.");

SIMPLE_ERRORCLASS(TranCorrectorFailed, "Failed to compute integrator coefficients.");

SIMPLE_ERRORCLASS(TranTimestepTooSmall, "Timestep too small. Transient analysis aborted.");

SIMPLE_ERRORCLASS(TranBadLteReference, "Unsupported relreflte value.");

SIMPLE_ERRORCLASS(TranBreakpointPanic, "Panic in breakpoint handling.");

SIMPLE_ERRORCLASS(TranNrSolverFailed, "Transient NR solver failed.");

ERRORCLASS(TranTableNoiseNotSupported)
    Id instance;
    Id srcName;
    TranTableNoiseNotSupported(Id instance, Id srcName) : instance(instance), srcName(srcName) {}
    std::string format() const {
        return "OSDI table noise not supported in instance '" + std::to_string(instance) + "', source '" + std::string(srcName) + "'.";
    }
END_ERRORCLASS(TranTableNoiseNotSupported);


// Operating point core functionality, assumes all circuit parameters and simulator options have been set
// This core uses no other core
class TranCore : public AnalysisCore {
public:
    typedef TranParameters Parameters;

    TranCore(
        OutputDescriptorResolver& parentResolver, TranParameters& params, OperatingPointCore& opCore, 
        Circuit& circuit, CommonData& commons, 
        CSCRealMatrix& jacobian, VectorRepository<double>& opSolution, VectorRepository<double>& solution, 
        VectorRepository<double>& states, 
        DelayLines& delayLines, DelayMatrixBindings<double*>& delayBindings 
    ); 
    ~TranCore();
    
    TranCore           (const TranCore&)  = delete;
    TranCore           (      TranCore&&) = delete;
    TranCore& operator=(const TranCore&)  = delete;
    TranCore& operator=(      TranCore&&) = delete;

    bool addCoreOutputDescriptors(ErrorConsumer& errors);
    bool addDefaultOutputDescriptors(ErrorConsumer& errors);
    bool resolveOutputDescriptors(bool strict, ErrorConsumer& errors);

    std::tuple<bool, bool> preMapping(ErrorConsumer& errors);
    bool populateStructures(ErrorConsumer& errors);

    bool rebuild(ErrorConsumer& errors);
    bool initializeOutputs(const std::string& name, ErrorConsumer& errors);
    void install(ProgressReporter* p);
    CoreCoroutine coroutine(bool continuePrevious, ErrorConsumer& errors);
    bool run(bool continuePrevious, ErrorConsumer& errors);
    bool finalizeOutputs(ErrorConsumer& errors);
    bool deleteOutputs(Id name, ErrorConsumer& errors);

    // One evaluation at the solution being accepted (time t, timestep dt) with final step enabled and initial step disabled
    // Returns (ok, aborted)
    std::tuple<bool, bool> finalEvaluation(double t, double dt, ErrorConsumer& errors);

    void dump(std::ostream& os) const;

    TranNRSolver& solver() { return nrSolver; }

    void setLinearSolver(RealSparseSolver* solver) { nrSolver.setLinearSolver(solver); };

    // Slot number used for ic forces, by default 2 
    // Analysies like PSS, use slot 3 in continue mode
    // TranCore writes only slot 2
    void setIcForcesSlot(size_t n) { icForcesSlot = n; };

    static Id icmodeOp;
    static Id icmodeUic;
    static Id methodAM;
    static Id methodBDF;
    static Id methodGear;
    static Id methodEuler;
    static Id methodTrapezoidal;
    static Id methodBDF2;
    static Id methodGear2;
    static Id noiseZoh;
    static Id noiseSde;

protected:
    VectorRepository<double>& opSolution; // Solution history
    CSCRealMatrix& jacobian; // Resistive Jacobian
    VectorRepository<double>& solution; // Solution history
    VectorRepository<double>& states; // Circuit states

    RealVector predictedSolution;
    RealVector scaledLte;

    std::unique_ptr<OutputRawfile> outfile;

    bool finished; 

    PreprocessedUserForces preprocessedIc;
    // Forces uicForces;

    const IntegratorCoeffs& getIntegCoeffs() const { return integCoeffs; }
    const CircularBuffer<double>& getPastTimesteps() const { return pastTimesteps; }

    // Called after NR solver finishes to inject a custom breakpoint
    // Return value: breakpoint time, discontinuity
    virtual std::tuple<double, bool> injectBreakpoint(double tSolve) { return std::make_tuple(0, false); };

    // Called at every accepted timestep before pastTimesteps and tk are updated
    // Returns ok, step bound. If ok is false abort the analysis.
    virtual std::tuple<bool, double> onTimestepAccepted(double tSolve, double hk, Int order, ErrorConsumer& errors) { return std::make_tuple(true, 0); }

protected:
    TranParameters& params;

    // Use preprocessedIc prepared by a derived class. 
    // Behaves as icmode=uic with ic=<value vector>, except that
    // a derived class fills the preprocessedIc structure, 
    // instead of it being built from ic=<value vector>. 
    // Used by PSS. Off by default. 
    bool usePreprocessedIc {false}; 

private:
    std::tuple<bool, size_t, size_t, size_t> countNoiseSources(ErrorConsumer& errors) const;
    bool evalAndLoadWrapper(EvalSetup& evalSetup, LoadSetup& loadSetup, ErrorConsumer& errors);

    // Update breakpoint, but only if it is after last
    void updateBreakPoint(double& bp, double candidate, double last) { if (candidate<bp && candidate>last) bp = candidate; };

    // Cut, extend (up to hkUpper), or shorten timestep hk starting at cutOrigin due to breakpoint cutPoint
    // Returns new timestep and new solve point
    std::tuple<double, double> cutTimestep(double cutOrigin, double cutPoint, double hk, double hkUpper, Int debug);

    VectorRepository<double> filteredSolution;
    
    RealVector noiselessSolution;

    OperatingPointCore& opCore_;
    NRSettings nrSettings;
    // integCoeffs and pastTimesteps declared before nrSolver: nrSolver's init
    // list binds references to them, so both must be fully constructed first.
    IntegratorCoeffs integCoeffs;
    CircularBuffer<double> pastTimesteps;

    TranNRSolver nrSolver;
    IntegratorCoeffs predictorCoeffs;
    CircularBuffer<double> breakPoints;
    double acceptedBoundStep;
    double acceptedHmax;
    double acceptEventTime; // Event time (breakpoint) requested by the last accept()
    
    size_t nPoints;
    double tk;
    size_t icForcesSlot;
    
    // Transient noise
    std::mt19937_64 randomGenerator;
    std::unique_ptr<TimeDomainNoiseBlock<std::mt19937_64>> whiteBlock;
    std::unique_ptr<TimeDomainNoiseBlock<std::mt19937_64>> flickerBlock;

    // Delay
    DelayLines& delayLines_;
    DelayMatrixBindings<double*>& delayBindings_;
    CircularBuffer<double> timepointHistory_;
};

}

#endif
