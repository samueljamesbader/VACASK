#ifndef __ANCOREACXF_DEFINED
#define __ANCOREACXF_DEFINED

#include <memory>
#include "circuit.h"
#include "core.h"
#include "coreop.h"
#include "cscmatrix.h"
#include "solver.h"
#include "output.h"
#include "flags.h"
#include "outrawfile.h"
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

// AC small-signal transfer function analysis
// Assuming t=0 first solves for operating point (x0)
//   f(x0) = 0
// where f(x) is the resistive residual. 
// Then it linearizes the circuit by computing the resistive Jacobian Jr
// (Jacobian of f(x)) and the reactive Jacobian Jc (Jacobian of q(x)) 
// at x=x0 and solves
//   (Jr + omega Jc) X = U
// for each independent source in the system. U is set to reflect the 
// source's magnitude 1 and phase 0. 
// The obtained X is used for computing 
// - the small-signal transfer function from the independent source's mag 
//   parameter to the output defined by a node or a pair of nodes, 
// - the small-signal input impedance and admittance felt by a source 
//   at its terminals
// Frequency is swept across the given range. 
// See coreac.h for details on the frequency sweep. 
// 
// See coreop.h on how to specify nodesets. 

typedef struct ACXFParameters {
    OperatingPointParameters opParams;
    
    Value out {""};   // Output node or node pair (string vector)
    Real from {0};    // Start frequency for step and dec/oct/lin sweep
    Real to {0};      // Stop frequency for step and dec/oct/lin sweep
    Real step {0};    // Step size for step sweep
    Id mode {Id()};   // Mode for dec/oct/lin sweep
    Int points {0};   // Number of points for dec/oct/lin sweep
    Value values {0}; // Vector of values for values sweep
    Int write {1};    // Write the results to a file
                      // writeop is the write parameter of op core
                      // nodeset and store parameters of the op core are also exposed.
                      // opsolve is the solve parameter of the op core
                      // opsolver is the solver parameter of the op core
    Id solver {};     // Linear solver to use, overrides smsigsolver option

    ACXFParameters();
} ACXFParameters;


ERRORCLASS(AcxfSourceNotFound)
    Id instance;
    AcxfSourceNotFound(Id instance) : instance(instance) {}
    std::string format() const { return "Source '" + std::string(instance) + "' not found."; }
END_ERRORCLASS(AcxfSourceNotFound);

ERRORCLASS(AcxfNotSource)
    Id instance;
    AcxfNotSource(Id instance) : instance(instance) {}
    std::string format() const { return "Instance '" + std::string(instance) + "' is not a source."; }
END_ERRORCLASS(AcxfNotSource);

SIMPLE_ERRORCLASS(AcxfSweepSetupFailed, "Failed to set up the AC transfer function sweep.");

SIMPLE_ERRORCLASS(AcxfSweepComputeFailed, "AC transfer function sweep point computation failed.");

SIMPLE_ERRORCLASS(AcxfEvalAndLoadFailed, "Jacobian evaluation failed.");

SIMPLE_ERRORCLASS(AcxfMatrixError, "AC transfer function matrix error.");

SIMPLE_ERRORCLASS(AcxfSolutionNotFinite, "Solution component is not finite.");

SIMPLE_ERRORCLASS(AcxfOperatingPointFailed, "Operating point analysis failed.");

SIMPLE_ERRORCLASS(AcxfSingularMatrix, "Matrix is close to singular.");

SIMPLE_ERRORCLASS(AcxfBadFrequency, "Frequency value cannot be converted to real.");

SIMPLE_ERRORCLASS(AcxfDelayBindFailed, "Failed to bind delay lines to the AC transfer function matrix.");

SIMPLE_ERRORCLASS(AcxfBindFailed, "Failed to bind the AC transfer function matrix.");

ERRORCLASS(AcxfSweepAborted)
    double frequency;
    AcxfSweepAborted(double frequency) : frequency(frequency) {}
    std::string format() const {
        if (frequency >= 0) {
            return "Leaving frequency sweep at frequency=" + std::to_string(frequency) + ".";
        }
        return "Leaving frequency sweep.";
    }
END_ERRORCLASS(AcxfSweepAborted);


class ACXFCore : public AnalysisCore {
public:
    typedef ACXFParameters Parameters;

    ACXFCore(
        OutputDescriptorResolver& parentResolver, ACXFParameters& params, OperatingPointCore& opCore, std::unordered_map<Id,size_t>& sourceIndex, 
        Circuit& circuit, CommonData& commons, 
        CSCRealMatrix& dcJacobian, VectorRepository<double>& dcSolution, VectorRepository<double>& dcStates, 
        CSCComplexMatrix& acMatrix, Vector<Complex>& acSolution, 
        std::vector<Instance*>& sources, Vector<Complex>& tf, Vector<Complex>& yin, Vector<Complex>& zin, 
        DelayLines& delayLines, DelayMatrixBindings<Complex*>& delayBindings
    ); 
    ~ACXFCore();
    
    ACXFCore           (const ACXFCore&)  = delete;
    ACXFCore           (      ACXFCore&&) = delete;
    ACXFCore& operator=(const ACXFCore&)  = delete;
    ACXFCore& operator=(      ACXFCore&&) = delete;

    bool addCoreOutputDescriptors(ErrorConsumer& errors);
    bool addDefaultOutputDescriptors(ErrorConsumer& errors);
    bool resolveOutputDescriptors(bool strict, ErrorConsumer& errors);

    void setLinearSolver(ComplexSparseSolver* solver) { cxSolver_ = solver; };

    bool rebuild(ErrorConsumer& errors);
    bool initializeOutputs(const std::string& name, ErrorConsumer& errors);
    CoreCoroutine coroutine(bool continuePrevious, ErrorConsumer& errors);
    std::tuple<bool, bool, bool> run(bool continuePrevious, ErrorConsumer& errors);
    bool finalizeOutputs(ErrorConsumer& errors);
    bool deleteOutputs(Id name, ErrorConsumer& errors);

    void dump(std::ostream& os) const;

    OperatingPointCore& opCore_;
    std::unique_ptr<OutputRawfile> outfile;

protected:
    static constexpr size_t bucketSize = 1;
    
    VectorRepository<double>& dcSolution;
    VectorRepository<double>& dcStates;
    CSCRealMatrix& dcJacobian;
    CSCComplexMatrix& acMatrix; 
    Vector<Complex>& acSolution;

    std::unordered_map<Id,size_t>& sourceIndex;
    std::vector<Instance*>& sources;
    Vector<Complex>& tf;
    Vector<Complex>& yin;
    Vector<Complex>& zin;

    ACXFParameters& params;

    DelayLines& delayLines_;
    DelayMatrixBindings<Complex*>& delayBindings_;

    double frequency;

private:
    UnknownNameResolver resolver_;

    ComplexSparseSolver* cxSolver_;
};

}

#endif
