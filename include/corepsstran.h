#ifndef __COREPSSTRAN_DEFINED
#define __COREPSSTRAN_DEFINED

// corepsstran.h
//
// PssTranCore - TranCore subclass for PSS-SHOOT inline sensitivity integration.
//
// Reference:
//   T. Djurhuus and V. Krozer, "A Novel Phase-Noise Module for the
//   QUCS Circuit Simulator. Part I: the Periodic Steady-State",
//   arXiv:2512.10373v1, December 2025.
//
// The sensitivity matrix Phi(t) satisfies the linearised DAE:
//
//   C(t) * dPhi/dt + G(t) * Phi = 0,   Phi(t0) = I
//
// Discretised with the same BDF LMS scheme as the transient integrator:
//
//   Alr_k * Phi_k = C_k * sum_{i=0}^{p-1} asc[i] * Phi_{k-i-1}
//
// or in AM LMS scheme:
//
//   (C_k + h_k*b0*G_k) * Phi_k = C_{k-1} * Phi_{k-1} - h_k * sum_{i=1}^{p} (b_i/b0) * G_{k-i} * Phi_{k-i}
//
// Multiplying through by alpha_k = 1/(h_k*b0) = ic.leadingCoeff():
//
//   Alr_k * Phi_k = alpha_k * C_{k-1} * Phi_{k-1}
//                 - sum_{i=0}^{p-1} bsc[i] * G_{k-i-1} * Phi_{k-i-1}
//
// where bsc[i] = ic.bScaled()[i] = b_{i+1}/b0 (no h_k factor).
//
// where Alr_k = G_k + alpha_k * C_k is the already-evaluated transient
// Jacobian (identical to the NR Jacobian at the converged timestep).
//
// Integration strategy:
//
//   postAccept() is called by TranCore at each accepted step with
//   jacobian holding the factored Alr_k = G_k + alpha_k * C_k.
//
//   1. Alr_k: copied from jacobian.data() directly — no re-evaluation.
//
//   2. C_k: evaluated with a single evalAndLoad pass (needed for the RHS).
//
//   3. Alr_k is refactored from the copied Ax values (refactor reuses
//      the symbolic factorisation stored in lastAlr_ from its rebuild()).
//
//   4. RHS[:,j] = C_k * phiSum[:,j]  for j = 0..n-1, where
//      phiSum = sum_{si} asc[si] * phiHist[si].
//
//   5. Single block solve: lastAlr_ * PhiT_new = RHS  (solve, nrhs=n).
//      RHS is column-major so solver can solve all n columns in one call.
//
//   6. advance() phiHist (ring buffer, capacity maxOrder+2): the just-solved
//      future slot becomes the new current one, at(0).
//
// After the shoot completes, phiHist_.at(0) already holds PhiT directly. PsiT
// (the period sensitivity dxT/dT, theory/pss.md "Computing Psi_T") is a
// property of the LAST accepted step only, not something to accumulate over
// the whole shoot - so it is computed once, on demand, by computePsiT(),
// instead of at every postAccept() call (which would cost every
// step of the shoot an extra n-sized solve for a value nothing reads until
// the shoot is over). computePsiT() differentiates the last step's LMS
// coefficients with respect to its own step size using the generic,
// any-order/any-method formulae of theory/numint.md ("Sensitivity of
// a_{-1}, a_i, b_i to h_k"), applied to a fresh copy of TranCore's own
// integCoeffs member (getIntegCoeffs()) taken at that point - it still
// holds exactly the last accepted step's coefficients, untouched since
// postAccept() returned for that step.
//
// Memory:
//   phiHist_, qHist_, qDotHist_: fixed-capacity ring buffers (maxOrder+2
//   slots each), sized once in rebuild() for the worst-case order - no
//   per-step (re)allocation. phiHist_ alone is O(maxOrder * n^2) doubles.
//   lastAlr_, scratchC_: two sparse matrices matching jacobian's sparsity.

#include <memory>
#include "ansupport.h"
#include "coretran.h"
#include "densematrix.h"
#include "cscmatrix.h"
#include "solver.h"
#include "common.h"

namespace NAMESPACE {

SIMPLE_ERRORCLASS(PssTranAlrScratchRebuild, "PssTranCore: failed to rebuild Alr scratch matrix.");

SIMPLE_ERRORCLASS(PssTranCScratchRebuild, "PssTranCore: failed to rebuild C scratch matrix.");

ERRORCLASS(PssTranEvalCFailed)
    double t;
    PssTranEvalCFailed(double t) : t(t) {}
    std::string format() const { return "PssTranCore: evalAndLoad(C) failed at t=" + std::to_string(t) + "."; }
END_ERRORCLASS(PssTranEvalCFailed);

ERRORCLASS(PssTranLoadCFailed)
    double t;
    PssTranLoadCFailed(double t) : t(t) {}
    std::string format() const { return "PssTranCore: reactive Jacobian load failed at t=" + std::to_string(t) + "."; }
END_ERRORCLASS(PssTranLoadCFailed);

ERRORCLASS(PssTranLoadNoiseFailed)
    double t;
    PssTranLoadNoiseFailed(double t) : t(t) {}
    std::string format() const { return "PssTranCore: noise modulation load failed at t=" + std::to_string(t) + "."; }
END_ERRORCLASS(PssTranLoadNoiseFailed);

ERRORCLASS(PssTranLoadGFailed)
    double t;
    PssTranLoadGFailed(double t) : t(t) {}
    std::string format() const { return "PssTranCore: resistive Jacobian load failed at t=" + std::to_string(t) + "."; }
END_ERRORCLASS(PssTranLoadGFailed);

ERRORCLASS(PssTranAlrFactorizationFailed)
    double t;
    PssTranAlrFactorizationFailed(double t) : t(t) {}
    std::string format() const { return "PssTranCore: Alr refactorisation failed at t=" + std::to_string(t) + "."; }
END_ERRORCLASS(PssTranAlrFactorizationFailed);

ERRORCLASS(PssTranCPhiProductFailed)
    double t;
    UnknownIndex column;
    PssTranCPhiProductFailed(double t, UnknownIndex column) : t(t), column(column) {}
    std::string format() const {
        return "PssTranCore: C*Phi product failed at t=" + std::to_string(t) + ", column " + std::to_string(column) + ".";
    }
END_ERRORCLASS(PssTranCPhiProductFailed);

ERRORCLASS(PssTranGPhiProductFailed)
    double t;
    UnknownIndex column;
    PssTranGPhiProductFailed(double t, UnknownIndex column) : t(t), column(column) {}
    std::string format() const {
        return "PssTranCore: G*Phi product failed at t=" + std::to_string(t) + ", column " + std::to_string(column) + ".";
    }
END_ERRORCLASS(PssTranGPhiProductFailed);

ERRORCLASS(PssTranBlockAlrSolveFailed)
    double t;
    PssTranBlockAlrSolveFailed(double t) : t(t) {}
    std::string format() const { return "PssTranCore: block Alr solve failed at t=" + std::to_string(t) + "."; }
END_ERRORCLASS(PssTranBlockAlrSolveFailed);

SIMPLE_ERRORCLASS(PssTranPsiSensitivityFailed, "PssTranCore: Psi_T coefficient sensitivity computation failed.");

SIMPLE_ERRORCLASS(PssTranPsiSolveFailed, "PssTranCore: Psi_T solve failed.");

SIMPLE_ERRORCLASS(PssTranNoAcceptedSteps, "PssTranCore: no accepted steps since clearTrajectory(). PhiT is not available.");

SIMPLE_ERRORCLASS(PssTranNoTrajectory, "PssTranCore: no trajectory captured. Call enableTrajectoryCapture() before the final shoot.");

SIMPLE_ERRORCLASS(PssTranOmegaScratchRebuild, "PssTranCore: failed to rebuild scratch matrix for Omega integration.");

ERRORCLASS(PssTranScratchRefactorFailed)
    Int k;
    PssTranScratchRefactorFailed(Int k) : k(k) {}
    std::string format() const {
        return "PssTranCore: scratchA refactor failed at backward step k=" + std::to_string(k) + ".";
    }
END_ERRORCLASS(PssTranScratchRefactorFailed);

ERRORCLASS(PssTranCTProductFailed)
    Int k;
    Int i;
    PssTranCTProductFailed(Int k, Int i) : k(k), i(i) {}
    std::string format() const {
        return "PssTranCore: C^T product failed at backward step k=" + std::to_string(k) + " i=" + std::to_string(i) + ".";
    }
END_ERRORCLASS(PssTranCTProductFailed);

ERRORCLASS(PssTranGTProductFailed)
    Int k;
    Int i;
    PssTranGTProductFailed(Int k, Int i) : k(k), i(i) {}
    std::string format() const {
        return "PssTranCore: G^T product failed at backward step k=" + std::to_string(k) + " i=" + std::to_string(i) + ".";
    }
END_ERRORCLASS(PssTranGTProductFailed);

ERRORCLASS(PssTranTSolveBlockFailed)
    Int k;
    PssTranTSolveBlockFailed(Int k) : k(k) {}
    std::string format() const {
        return "PssTranCore: tsolveBlock failed at backward step k=" + std::to_string(k) + ".";
    }
END_ERRORCLASS(PssTranTSolveBlockFailed);

class PssTranCore : public TranCore {
public:
    PssTranCore(
        OutputDescriptorResolver& parentResolver,
        TranParameters& params,
        OperatingPointCore& opCore,
        Circuit& circuit,
        CommonData& commons,
        CSCRealMatrix& jacobian,
        VectorRepository<double>& opSolution,
        VectorRepository<double>& solution,
        VectorRepository<double>& states, 
        DelayLines& delayLines, 
        DelayMatrixBindings<double*>& delayBindings 
    );

    PssTranCore           (const PssTranCore&)  = delete;
    PssTranCore           (      PssTranCore&&) = delete;
    PssTranCore& operator=(const PssTranCore&)  = delete;
    PssTranCore& operator=(      PssTranCore&&) = delete;

    bool initializeOutputs(Id name, ErrorConsumer& errors);

    // Hides TranCore::rebuild().  Calls TranCore::rebuild() then rebuilds
    // lastAlr_ and scratchC_ with the circuit sparsity pattern.
    bool rebuild(ErrorConsumer& errors);

    // Reset the sensitivity state before a new shooting iteration.
    // Sets every phiHist_ slot to Identity (Phi(t0) = I).
    // Must be called by PssCore before each run().
    bool clearTrajectory(ErrorConsumer& errors);

    // Populate preprocessedIc with all circuit unknowns from x0 so that
    // TranCore's UIC branch (nrSolver.setForces then solution = unknownValue_)
    // starts the shoot from x0 rather than zeros.
    // Must be called before run().
    void setShootIC(const Vector<double>& x0);

    // Is sensitivity information valid
    bool phiValid(ErrorConsumer& errors) {
        if (!phiValid_) {
            errors.push(PssTranNoAcceptedSteps{});
            return false;
        }
        return true;
    };

    // Return reference to current Phi
    DenseMatrix<double>& phiCurrent() { return phiHist_.at(0); };

    // Return reference to Psi_T. Valid only after computePsiT() has been
    // called following a converged shoot - unlike phiCurrent(), this is not
    // kept up to date at every accepted step.
    Vector<double>& psiCurrent() { return psiCurrent_; };

    // Compute Psi_T = dxT/dT (theory/pss.md, "Computing Psi_T") from the
    // last accepted step of the shoot. Must be called after the shoot has
    // finished (phiValid() true) and before the next clearTrajectory().
    bool computePsiT(ErrorConsumer& errors);

    // State x1 at the first accepted timepoint of the shoot (index 0 is the
    // ground bucket, same convention as the solution/x0 vectors). Valid after
    // the first postAccept() call since the last clearTrajectory().
    // Used by PssCore to estimate the phase vector alpha ~= (x1-x0)/h0.
    const Vector<double>& firstStepX() const { return firstStepX_; };

    // Step size h0 of the first accepted step of the shoot (t1-t0).
    double firstStepH() const { return firstStepH_; };

    // Enable time-domain Jacobian capture
    void enableTdJacobianCapture(double period, int N, bool noise=false);

    // Disable time-domain Jacobian capture
    void disableTdJacobianCapture() { jacSamplesCollectionEnabled = false; };

    // Interpolate captured samples to uniformly spaced timepoints, call after a successful shoot
    void interpolateTdSamples();

    // Retrieve stored Jacobians at timepoints
    std::tuple<const Vector<double>&, const Vector<double>&> capturedJacobians() { return std::tie(tdJacG, tdJacC); };

    // Retrieve stored noise modulation function values and flicker exponents
    std::tuple<const Vector<double>&, const Vector<double>&> capturedNoiseModulation() { return std::tie(tdNoiseModulation, tdNoiseExponent); };

    // Retrieve number of points
    int jacobianPointCount() { return tdJacPoints; };

    // Enable trajectory capture for the next shoot (call before final runShoot)
    void enableTrajectoryCapture();

    // Backwards-integrate the adjoint monodromy matrix
    bool integrateAdjointMonodromy(DenseMatrix<double>& Omega, ErrorConsumer& errors);

protected:
    // Called by TranCore at every accepted timestep with jacobian holding
    // the factored Alr_k = G_k + alpha_k * C_k from the NR solve.
    // Evaluates C_k, advances Phi through one BDF LMS step using a block
    // solve directly into phiHist_'s future slot, then advance()s it.
    virtual std::tuple<bool, double> postAccept(double tSolve, double hk, Int order, ErrorConsumer& errors) override;

private:
    // Record of data needed for backward adjoint integration at each accepted step
    struct StepRecord {
        Vector<double> aData;    // raw A_k values (size nnz)
        Vector<double> cData;    // raw C_k values (size nnz)
        Vector<double> gData;    // G_k = A_k - alpha_k * C_k  (size nnz)
        Vector<double> gammaC;   // alpha * a[i]    — coefficient for C term (size order)
        Vector<double> gammaG;   // -(b[i] / b1)   — coefficient for G term (size order)
        Int            order;
    };

    // Intermediate vector, holds one column of a C/G * Phi product before
    // it is scaled and accumulated into the new Phi.
    Vector<double> rhs_colbuf;

    // Scratch coefficients for postAccept(), reused across calls and
    // resized (not reallocated - same size in, no-op) to the current order
    // each time; a copy is taken into StepRecord for the accepted step.
    Vector<double> gammaC_;
    Vector<double> gammaG_;

    // Scratch RHS for computePsiT(), reused across calls and resized (not
    // reallocated - same size in, no-op) to n each time.
    Vector<double> psiTrhs_;

    // Current period sensitivity vector Psi(t)
    Vector<double> psiCurrent_;

    // State at the first accepted timepoint of the shoot, and its step size.
    // Captured once per shoot (see postAccept()), reset by clearTrajectory().
    Vector<double> firstStepX_;
    double         firstStepH_ {0.0};

    // Ring buffer of past Phi matrices, fixed capacity (worst-case order + 2,
    // sized and pre-resized-to-n×n in rebuild(), like qHist_/qDotHist_).
    // phiHist_.at(0) is the current PhiT (see phiCurrent()); at(i) for i>=1
    // is Phi from i steps back. postAccept() builds the new Phi
    // directly into the "future" slot (at(-1)) and solves it in place, then
    // advance()s - no separate current-Phi member, no snapshot-and-push.
    // Every slot is seeded to Identity in clearTrajectory() (Phi(t0)=I
    // exactly, not a placeholder), so there is no ramp-up special case:
    // reads of "not yet real" past entries correctly return I.
    CircularBuffer<DenseMatrix<double>> phiHist_;

    // Factored Alr = G + alpha*C from the most-recent accepted step.
    // Rebuilt in postAccept(), reused in computePsiT() as J_N.
    // Same sparsity as jacobian.
    CSCRealMatrix lastAlr_;
    std::unique_ptr<RealSparseSolver> lastAlrSolver_;

    // Scratch matrix for the unscaled reactive Jacobian C_k.
    // Filled by a single evalAndLoad pass in postAccept().
    // Used to form the Phi RHS columns.  Same sparsity as jacobian.
    CSCRealMatrix scratchC_;

    // Ring buffers of past reactive Jacobians C_k and resistive Jacobians
    // G_k = A_k - alpha_k * C_k (nnz-length raw CSC data arrays). Same
    // fixed-capacity/future-slot-then-advance() pattern as qHist_/qDotHist_
    // below: postAccept() copies C_k straight from jacobian.data()
    // into cHistData_'s future slot (plain std::copy, not an accumulating
    // evalAndLoad target, so no zeroing needed first - see clearTrajectory()/
    // postAccept()), computes G_k straight into gHistData_'s future
    // slot, then advance()s both.
    VectorRepository<double> cHistData_;
    VectorRepository<double> gHistData_;

    // Ring buffers of past reactive residuals q_k and their derivatives
    // qdot_k. Fixed capacity (worst-case order + 2, sized in rebuild()) so
    // postAccept() can write q_{k+1}/qdot_{k+1} straight into the
    // buffers' own "future" slot (at(-1)) with no extra copy, then just
    // advance() - see postAccept(). qHist_.at(0) / qDotHist_.at(0)
    // after the shoot's last call are q_N / qdot_N; at(i+1) is q_{N-1-i} /
    // qdot_{N-1-i} - exactly the history computePsiT() needs.
    VectorRepository<double> qHist_;
    VectorRepository<double> qDotHist_;

    // Step size h_k of the most-recent accepted step. TranCore's own
    // integCoeffs member (read via getIntegCoeffs()) stays valid and
    // unchanged for that same step from the moment postAccept()
    // returns until the next run() - nothing recomputes it in between - so
    // computePsiT() can copy it fresh, once, right when it needs to mutate
    // it (computeSensitivities()/scaleDifferentiatorSensitivities()); no
    // per-step copy or dedicated member for the coefficients themselves is
    // needed, only this step size (IntegratorCoeffs has no hk() accessor).
    double lastStepH_ {0.0};

    // True once postAccept() has successfully processed at least
    // one step after the last clearTrajectory() call.
    bool phiValid_;

    // False until prevCData_ has been populated for Adams-Moulton.
    bool prevCValid_;

    // Enable Jacobian samples collection
    bool jacSamplesCollectionEnabled {false}; 

    // Number of timepoints in time-domain Jacobians
    int tdJacPoints {0};

    // Time step for collecting time-domain Jacobians
    double tdJacPeriod {0.0};

    // Capture noise
    bool tdNoise {false};

    // Position at which to collect the next time-domain Jacobian point
    int tdJacPos;

    // Time at which to collect the next time-domain Jacobian point
    double tdJacTime;

    // Time-domain Jacobian data, timepoint stride equals nnz
    Vector<double> tdJacG;
    Vector<double> tdJacC;

    // Exact times at which time-domain Jacobians were stored
    Vector<double> tdJacTimes;

    // Time-domain noise modulation values (stride tdJacPoints, one block per slot)
    Vector<double> tdNoiseModulation;

    // Per-slot flicker exponent
    Vector<double> tdNoiseExponent;

    // Trajectory buffer populated during final shoot for adjoint monodromy integration
    std::vector<StepRecord> trajectory_;

    // If true, gamma, C_k and A_k values are stored during the transient run. Needed for adjoint monodromy integration.
    bool captureTrajectory_;
};

} // namespace NAMESPACE

#endif // __COREPSSTRAN_DEFINED
