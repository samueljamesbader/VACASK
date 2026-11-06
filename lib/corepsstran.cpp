// corepsstran.cpp
//
// PssTranCore implementation.
// See corepsstran.h for design description and algorithm context.

#include "corepsstran.h"
#include "ansupport.h"
#include "coretrancoef.h"
#include "densematrix.h"
#include "solklu.h"
#include "simulator.h"
#include "common.h"
#include <deque>
#include <utility>

namespace NAMESPACE {

PssTranCore::PssTranCore(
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
) : TranCore(parentResolver, params, opCore, circuit, commons,
             jacobian, opSolution, solution, states, delayLines, delayBindings),
    phiValid_(false),
    captureTrajectory_(false) {
}


// ----------------------------------------------------------------
// rebuild
// ----------------------------------------------------------------

bool PssTranCore::rebuild(ErrorConsumer& errors) {
    if (!TranCore::rebuild(errors)) return false;
    auto n = circuit.unknownCount();
    if (!lastAlr_.rebuild(circuit.sparsityMap(), n, errors)) {
        errors.push(PssTranAlrScratchRebuild{});
        return false;
    }

    // Linear solver for the LMS-weighted Jacobian Alr
    auto& options = circuit.simulatorOptions().core();
    auto solverId = params.opParams.solver;
    solverId = solverId?solverId:options.tdsolver;
    solverId = solverId?solverId:Simulator::defaultTdSolverId;
    lastAlrSolver_ = std::unique_ptr<RealSparseSolver>(RealSparseSolver::createSolver(solverId, lastAlr_, errors));
    if (!lastAlrSolver_ || !lastAlrSolver_->rebuild(errors)) {
        errors.push(PssTranAlrScratchRebuild{});
        return false;
    }

    // Resize AM scratch/history buffers to match Jacobian non-zero count.
    auto nnz = jacobian.nnz();

    if (!scratchC_.rebuild(circuit.sparsityMap(), n, errors)) {
        errors.push(PssTranCScratchRebuild{});
        return false;
    }

    // Size the q/qdot/Phi ring buffers for the worst-case order: they need
    // up to 'order' past points plus the current one (order+1 slots), and
    // postAccept() additionally needs a distinct "future" slot to
    // write the new point into before promoting it - so capacity is
    // order+2, matching the same "+2" margin TranCore uses when sizing its
    // own solution/states repositories for the future/current/past window.
    auto maxOrder = circuit.simulatorOptions().core().tran_maxord;
    qHist_.upsize(maxOrder + 2, n + 1);
    qDotHist_.upsize(maxOrder + 2, n + 1);
    cHistData_.upsize(maxOrder + 2, nnz);
    gHistData_.upsize(maxOrder + 2, nnz);

    // phiHist_ is a plain CircularBuffer<DenseMatrix<double>>, not a
    // VectorRepository, so upsize() only grows the slot array - each
    // matrix must be sized to n x n explicitly (once; upsize() moves
    // existing slots rather than reallocating them, so this is safe to
    // call again on a later rebuild() with a larger n too).
    phiHist_.upsize(maxOrder + 2);
    for (decltype(phiHist_.size()) i = 0; i < phiHist_.size(); i++) {
        phiHist_.at(i).resize(n, n, DenseMatrix<double>::Major::Column);
    }

    return true;
}


// ----------------------------------------------------------------
// setShootIC
// ----------------------------------------------------------------

void PssTranCore::setShootIC(const Vector<double>& x0) {
    // Populate preprocessedIc with every circuit unknown so that TranCore's
    // UIC branch (setForces -> unknownValue_ -> solution) starts the shoot
    // from x0.  setForces zeros unknownValue_ before applying forces, so we
    // must supply ALL unknowns here — not just the user-visible IC nodes.
    usePreprocessedIc = true;
    preprocessedIc.clear();
    auto nNodes = circuit.nodeCount();
    for (NodeIndex i = 0; i < nNodes; i++) {
        Node* nd = circuit.node(i);
        auto u = nd->unknownIndex();
        if (u > 0) {
            preprocessedIc.nodes.push_back(nd);
            preprocessedIc.nodeValues.push_back(x0[u]);
        }
    }
}


// ----------------------------------------------------------------
// clearTrajectory
// ----------------------------------------------------------------

bool PssTranCore::clearTrajectory(ErrorConsumer& errors) {
    phiValid_  = false;

    auto n = circuit.unknownCount();

    // Reset every phiHist_ slot to Identity - Phi(t0) = I exactly, not a
    // placeholder (see corepsstran.h). Looping at(0)..at(size-1) already
    // covers the future slot too: at(size-1) and at(-1) are the same
    // physical slot (walking size-1 steps into the past wraps around to
    // exactly one step into the future), so no separate future-slot reset
    // is needed here.
    for (decltype(phiHist_.size()) i = 0; i < phiHist_.size(); i++) {
        phiHist_.at(i).identity();
    }

    prevCValid_ = false;

    // Reset the C/G/q/qdot ring buffers: zero every slot. Same at(size-1)==
    // at(-1) identity as phiHist_ above means this already covers the
    // future slot too - no separate zeroFuture() needed.
    for (decltype(qHist_.size()) i = 0; i < qHist_.size(); i++) {
        cHistData_.zero(i);
        gHistData_.zero(i);
        qHist_.zero(i);
        qDotHist_.zero(i);
    }

    psiCurrent_.assign(n, 0.0);

    firstStepX_.clear();
    firstStepH_ = 0.0;

    rhs_colbuf.resize(n);

    // Get C_0 and q_0 by evaluating the reactive jacobian and residual at
    // this point. q_0 is written directly into qHist_'s own future slot,
    // then promoted - no separate temporary. qdot_0 is left at zero
    // (unavailable at t=0, no step has been taken yet - same reasoning as
    // the G_0 zero-seed below; confirmed harmless empirically, since qdot_0
    // is never actually read by the recursion before it's overwritten).
    jacobian.zero();
    EvalSetup es = solver().evalSetup();
    es.evaluateResistiveJacobian = false;
    es.evaluateReactiveJacobian  = true;
    es.evaluateResistiveResidual = false;
    es.evaluateReactiveResidual  = true;
    es.storeReactiveState        = true;
    es.evaluateOutvars           = false;
    es.allowBypass               = false;
    // OpenVAF-Reloaded generated idt(a,b) computes the correct reactive residual only
    // when EnableIntegration is true, which requires icEnabled false here
    // (see the analogous fix in coretran.cpp's esInit).
    es.icEnabled                 = false;
    es.enableLimiting            = false;
    es.initializeLimiting        = false;

    LoadSetup ls;
    ls.loadReactiveJacobian   = true;
    ls.reactiveJacobianFactor = 1.0;
    ls.reactiveResidual       = qHist_.futureData();   // future slot already zeroed above

    if (!circuit.evalAndLoad(commons, &es, &ls, nullptr, errors)) {
        errors.push(PssTranEvalCFailed{0.0});
        return false;
    }
    qHist_.advance();

    // Snapshot C_0 directly into cHistData_'s future slot, then promote -
    // no separate temporary (plain std::copy, not an accumulating load
    // target, so no zeroing needed first).
    std::copy(jacobian.axData(), jacobian.axData() + jacobian.nnz(), cHistData_.futureData());
    cHistData_.advance();
    // Seed G_0 with zeros — G_0 unavailable at t=0 (no NR solve yet).
    // Already zeroed by the full-buffer reset above; just promote it.
    gHistData_.advance();

    captureTrajectory_= false;

    return true;
}


// ----------------------------------------------------------------
// postAccept — inline Phi advancement
// ----------------------------------------------------------------
std::tuple<bool, double> PssTranCore::postAccept(double tSolve, double hk, Int order, ErrorConsumer& errors) {
    // Monodromy computation, performed for timepoints t>0
    if (tSolve>0) {
        // Read-only for the whole function - every use below (leadingCoeff(),
        // a(), b(), b1(), aScaled(), bScaled() via differentiate()) only reads
        // the coefficients TranCore already computed for this step, so a
        // reference avoids a copy on every accepted step. (computePsiT() is the
        // only place that ever needs a mutable copy, made once, after the shoot.)
        const IntegratorCoeffs& integCoeffs = getIntegCoeffs();
        auto                    n           = circuit.unknownCount();
        auto                    nnz         = jacobian.nnz();

        // First accepted step since clearTrajectory(): capture x1 and h0 for
        // PssCore's phase-vector estimate alpha ~= (x1-x0)/h0 (pss.md, "Choosing alpha").
        // phiValid_ is still false here; it is only set true at the end of this
        // function, so !phiValid_ identifies the first call after a reset.
        if (!phiValid_) {
            firstStepH_ = hk;
            firstStepX_ = solution.vector();
        }

        // Get Alr = G_k + alpha_k * C_k from the factored NR jacobian
        std::copy(jacobian.axData(), jacobian.axData() + nnz, lastAlr_.axData());
        bool forceFullFactorization = false;
        if (lastAlrSolver_->isFactored()) {
            // Refactor (if possible). A refactor failure is not fatal here.
            if (!lastAlrSolver_->refactor(errors)) {
                // Failed, try again by fully factoring
                forceFullFactorization = true;
            }
        }
        if (forceFullFactorization || !lastAlrSolver_->isFactored()) {
            // Full factorization
            if (!lastAlrSolver_->factor(errors)) {
                // Failed, give up. lastAlrSolver_->factor() has pushed the error.
                errors.push(PssTranAlrFactorizationFailed{tSolve});
                return std::make_tuple(false, 0);
            }
            // Full factorization recovered, drop the non-fatal refactor error
            if (forceFullFactorization) {
                errors.clear();
            }
        }

        // Get the current C_k and q(x_k) by using evalAndLoad. C_k will be saved
        // to jacobian; q(x_k) is written directly into qHist_'s own future slot
        // (promoted to current further down, after qdot_k is derived from it) -
        // no separate temporary.
        jacobian.zero();
        // Evaluate resistive Jacobian because later on we will need it
        EvalSetup es = solver().evalSetup();
        es.evaluateResistiveJacobian = true;
        es.evaluateReactiveJacobian  = true;
        es.evaluateResistiveResidual = true;
        es.evaluateReactiveResidual  = true;
        es.evaluateNoise             = tdNoise;
        es.storeReactiveState        = true;
        es.evaluateOutvars           = false;
        es.allowBypass               = false;
        // See the C_0/q_0 block above: icEnabled must be false for OpenVAF's
        // idt(a,b) to compute the correct reactive residual here too.
        es.icEnabled                 = false;
        es.enableLimiting            = false;
        es.initializeLimiting        = false;

        LoadSetup ls;
        ls.loadReactiveJacobian   = true;
        ls.reactiveJacobianFactor = 1.0;
        qHist_.zeroFuture();   // load targets accumulate (+=); the ring slot may hold stale data from size_ steps ago
        ls.reactiveResidual       = qHist_.futureData();

        if (!circuit.evalAndLoad(commons, &es, &ls, nullptr, errors)) {
            errors.push(PssTranEvalCFailed{tSolve});
            return std::make_tuple(false, 0);
        }
        // Snapshot current C_k directly into cHistData_'s future slot - no
        // separate temporary (plain std::copy, not an accumulating load target).
        std::copy(jacobian.axData(), jacobian.axData() + nnz, cHistData_.futureData());
        const Vector<double>& cSnap = cHistData_.futureVector();

        double alpha = integCoeffs.leadingCoeff();
        const Vector<double>& a = integCoeffs.a();
        const Vector<double>& b = integCoeffs.b();

        // G_k = A_k - alpha_k * C_k (lastAlr_.data() holds A_k; not modified by
        // refactor), written directly into gHistData_'s future slot.
        Vector<double>& gSnap = gHistData_.futureVector();
        for (Int j = 0; j < nnz; j++)
            gSnap[j] = lastAlr_.axData()[j] - alpha * cSnap[j];

        // gammaC_[p] = alpha * a[p]    — coefficient for the C term
        // gammaG_[p] = -(b[p] / b1)   — coefficient for the G term (zero for BDF)
        // Resized (not reallocated when order is unchanged from the last step,
        // the common case) rather than freshly constructed every call.
        gammaC_.assign(order, 0.0);
        gammaG_.assign(order, 0.0);
        for (int p = 0; !a.empty() && p < std::min(order, (Int)a.size()); p++)
            gammaC_[p] = alpha * a[p];
        for (int p = 0; !b.empty() && p < std::min(order, (Int)b.size()); p++)
            gammaG_[p] = -(b[p] / integCoeffs.b1());

        // Retain this step's size - computePsiT() needs h_{N-1} for whichever
        // step turns out to be the shoot's last. The coefficients themselves
        // don't need saving here: TranCore's own integCoeffs member stays valid
        // for this same step until the next run(), so computePsiT() reads it
        // fresh via getIntegCoeffs() when it actually needs a mutable copy.
        lastStepH_ = hk;

        // Build right-hand side: sum_p (gammaC[p]*C_{k-p} + gammaG[p]*G_{k-p}) * Phi_{k-p}
        // Accumulated directly into phiHist_'s future slot (distinct from every
        // at(p) read below, p=0..order-1 - see corepsstran.h), so it can be
        // solved in place and then advance()d straight into the current slot,
        // with no separate phiCurrent_ member and no snapshot-and-push.
        DenseMatrix<double>& phiFuture = phiHist_.at(-1);
        phiFuture.zero();
        VectorView rhsColBufView(rhs_colbuf);
        for (int p = 0; p < order; p++) {
            DenseMatrix<double>& Phi_kmi = phiHist_.at(p);

            // C_{k-p} * Phi_{k-p} contribution
            std::copy(cHistData_.at(p).begin(), cHistData_.at(p).end(), scratchC_.axData());
            for (decltype(n) j = 0; j < n; j++) {
                auto rhs_col = phiFuture.column(j);
                if (!scratchC_.product(Phi_kmi.column(j), rhs_colbuf, errors)) {
                    errors.push(PssTranCPhiProductFailed{tSolve, j});
                    return std::make_tuple(false, 0);
                }
                rhs_col.addScaled(rhsColBufView, gammaC_[p]);
            }

            // G_{k-p} * Phi_{k-p} contribution (AM methods only; gammaG_[p]==0 for BDF)
            if (gammaG_[p] != 0.0) {
                std::copy(gHistData_.at(p).begin(), gHistData_.at(p).end(), scratchC_.axData());
                for (decltype(n) j = 0; j < n; j++) {
                    auto rhs_col = phiFuture.column(j);
                    if (!scratchC_.product(Phi_kmi.column(j), rhs_colbuf, errors)) {
                        errors.push(PssTranGPhiProductFailed{tSolve, j});
                        return std::make_tuple(false, 0);
                    }
                    rhs_col.addScaled(rhsColBufView, gammaG_[p]);
                }
            }
        }

        // Solve for Phi_k
        // Alr * Phi_k = sum_{i=1}^order (gamma_i * C_k-i * Phi_k-i)
        if (!lastAlrSolver_->solve(phiFuture.data().data(), static_cast<MatrixEntryIndex>(n), errors)) {
            errors.push(PssTranBlockAlrSolveFailed{tSolve});
            return std::make_tuple(false, 0);
        }
        phiHist_.advance();   // phiHist_.at(0) now holds PhiT at this step

        // qdot_{k+1} via the standard LMS derivative-form reconstruction
        // (numint.md, "Derivative at the new timepoint"): needed only for the
        // final, last-step Psi_T formula (pss.md, "Computing Psi_T"), evaluated
        // once after the whole shoot finishes by computePsiT(). q_{k+1} was
        // already written directly into qHist_'s future slot above (the
        // evalAndLoad target); qdot_{k+1} is written directly into qDotHist_'s
        // future slot here - no temporaries either way. Both ring buffers are
        // promoted (old future becomes new current) right after.
        integCoeffs.differentiate(qHist_, qDotHist_, qDotHist_.futureVector());
        qHist_.advance();
        qDotHist_.advance();

        // If trajectory capture is enabled, store data needed for adjoint
        // integration. rec.cData/gData copy cSnap/gSnap (references into the
        // ring buffers' future slots); StepRecord needs its own independent
        // copy regardless, since those slots get reused later in the shoot.
        if (captureTrajectory_) {
            StepRecord rec;
            rec.aData  = Vector<double>(lastAlr_.axData(), lastAlr_.axData() + nnz);
            rec.cData  = cSnap;
            rec.gData  = gSnap;
            rec.gammaC = gammaC_;
            rec.gammaG = gammaG_;
            rec.order  = order;
            trajectory_.push_back(std::move(rec));
        }

        // Phi/C_k/G_k/q_k/qdot_k were all built directly into their ring
        // buffers' future slots above; promote C_k/G_k now (the others were
        // already advance()d where they were produced).
        cHistData_.advance();
        gHistData_.advance();

        phiValid_ = true;
    }

    // Time-domain Jacobian collection
    // First point (t=0) restarts collection
    if (jacSamplesCollectionEnabled && hk==0) {
        tdJacPos = 0;
        tdJacTime = 0;
    }
    // Collect if within time tolerance of tdJacTime or after it
    if (
        jacSamplesCollectionEnabled && tdJacPos<tdJacPoints && (
            std::abs(tSolve-tdJacTime)<=timeRelativeTolerance*std::max(tSolve, tdJacTime) ||
            tSolve>tdJacTime
        )
    ) {
        LoadSetup ls;
        auto nnz = jacobian.nnz();

        // If this is the first point, eval was performed by coretran
        // For later points eval was perfromed by monidromy computation
        // In both cases resistive and reactive Jacobians are computed. 

        // Load reactive Jacobian at this timepoint, then copy it to slot tdJacPos
        jacobian.zero();
        ls.loadReactiveJacobian   = true;
        ls.reactiveJacobianFactor = 1.0;
        if (!circuit.evalAndLoad(commons, nullptr, &ls, nullptr, errors)) {
            errors.push(PssTranLoadCFailed{tSolve});
            return std::make_tuple(false, 0);
        }
        std::copy(jacobian.axData(), jacobian.axData() + nnz, tdJacC.data() + nnz*tdJacPos);

        // Load resistive Jacobian at this timepoint, then copy it to slot tdJacPos
        jacobian.zero();
        ls.loadReactiveJacobian = false;
        ls.loadResistiveJacobian = true;
        if (!circuit.evalAndLoad(commons, nullptr, &ls, nullptr, errors)) {
            errors.push(PssTranLoadGFailed{tSolve});
            return std::make_tuple(false, 0);
        }
        std::copy(jacobian.axData(), jacobian.axData() + nnz, tdJacG.data() + nnz*tdJacPos);

        // Load noise modulation function values at this timepoint
        if (tdNoise) {
            LoadSetup noiseLs;
            noiseLs.noiseModulationFunction = &tdNoiseModulation;
            noiseLs.noiseSourceStride       = tdJacPoints;
            noiseLs.noiseExponent           = &tdNoiseExponent;
            noiseLs.jacobianLoadOffset      = tdJacPos;
            if (!circuit.evalAndLoad(commons, nullptr, &noiseLs, nullptr, errors)) {
                errors.push(PssTranLoadNoiseFailed{tSolve});
                return std::make_tuple(false, 0);
            }
        }

        // Record exact sample time
        tdJacTimes[tdJacPos] = tSolve;

        // Sample times passed by this step reuse this sample
        auto pos0 = tdJacPos;
        tdJacPos++;
        while (tdJacPos<tdJacPoints) {
            tdJacTime = tdJacPeriod/tdJacPoints*tdJacPos;
            if (
                std::abs(tSolve-tdJacTime)>timeRelativeTolerance*std::max(tSolve, tdJacTime) &&
                tSolve<tdJacTime
            ) {
                break;
            }
            std::copy(tdJacC.data() + nnz*pos0, tdJacC.data() + nnz*(pos0+1), tdJacC.data() + nnz*tdJacPos);
            std::copy(tdJacG.data() + nnz*pos0, tdJacG.data() + nnz*(pos0+1), tdJacG.data() + nnz*tdJacPos);
            if (tdNoise) {
                auto nSlots = tdNoiseModulation.size()/tdJacPoints;
                for(size_t s=0; s<nSlots; s++) {
                    tdNoiseModulation[s*tdJacPoints + tdJacPos] = tdNoiseModulation[s*tdJacPoints + pos0];
                }
            }
            tdJacTimes[tdJacPos] = tSolve;
            tdJacPos++;
        }

        // Finished, collect nothing until the next first point
        if (tdJacPos>=tdJacPoints) {
            tdJacTime = std::numeric_limits<double>::infinity();
        }
    }
    if (jacSamplesCollectionEnabled) {
        return std::make_tuple(true, tdJacTime-tSolve);
    } else {
        return std::make_tuple(true, 0);
    }
}

// ----------------------------------------------------------------
// integrateAdjointMonodromy
// ----------------------------------------------------------------
bool PssTranCore::integrateAdjointMonodromy(DenseMatrix<double>& Omega, ErrorConsumer& errors) {
    if (trajectory_.empty()) {
        errors.push(PssTranNoTrajectory{});
        return false;
    }

    auto n   = circuit.unknownCount();
    auto nnz = jacobian.nnz();

    // Omega_N = I  (initial condition at t=T0)
    Omega.resize(n, n, DenseMatrix<double>::Major::Column);
    Omega.identity();

    // History is built in this function and not needed anywhere else, so declare it here
    std::deque<DenseMatrix<double>> omegaHist;
    omegaHist.push_front(Omega);  // seed with Omega_N = I

    // Scratch KLU matrix for A_k (for tsolve) and C_k (for tproduct)
    CSCRealMatrix scratchA;
    CSCRealMatrix scratchC;
    CSCRealMatrix scratchG;
    if (!scratchA.rebuild(circuit.sparsityMap(), n, errors)) {
        errors.push(PssTranOmegaScratchRebuild{});
        return false;
    }
    KluRealSparseSolver scratchASolver(scratchA);
    if (!scratchASolver.rebuild(errors)) {
        errors.push(PssTranOmegaScratchRebuild{});
        return false;
    }
    if (!scratchC.rebuild(circuit.sparsityMap(), n, errors)) {
        errors.push(PssTranOmegaScratchRebuild{});
        return false;
    }
    if (!scratchG.rebuild(circuit.sparsityMap(), n, errors)) {
        errors.push(PssTranOmegaScratchRebuild{});
        return false;
    }

    Int nSteps = static_cast<Int>(trajectory_.size());


    // 1. Find the absolute maximum LMS stencil depth used in this transient.
    // This allows us to trim the history buffer safely without making ANY
    // assumptions about the underlying integration method (BDF, AM, Gear, etc.).
    Int maxLMSOrder = 1;
    for (const auto& rec : trajectory_) {
        if (rec.order > maxLMSOrder) {
            maxLMSOrder = rec.order;
        }
    }

    // Walk trajectory in reverse (backward in time)
    for (Int k = nSteps - 1; k >= 0; k--) {
        // 1. Fetch A_k and C_k
        // trajectory_ stores step m+1 at index m. So A_k is at index k-1.
        // By periodicity, A_0 = A_N and C_0 = C_N, found at nSteps-1.
        Int acIdx = (k == 0) ? (nSteps - 1) : (k - 1);
        const StepRecord& acRec = trajectory_[acIdx];

        // Load A_k into scratchA and refactor for tsolve
        std::copy(acRec.aData.begin(), acRec.aData.end(), scratchA.axData());
        bool forceFullFactorization = false;
        if (scratchASolver.isFactored()) {
            // Refactor (if possible). A refactor failure is not fatal here.
            if (!scratchASolver.refactor(errors)) {
                // Failed, try again by fully factoring
                forceFullFactorization = true;
            }
        }
        if (forceFullFactorization || !scratchASolver.isFactored()) {
            // Full factorization
            if (!scratchASolver.factor(errors)) {
                // Failed, give up. scratchASolver.factor() has pushed the error.
                errors.push(PssTranScratchRefactorFailed{k});
                return false;
            }
            // Full factorization recovered, drop the non-fatal refactor error
            if (forceFullFactorization) {
                errors.clear();
            }
        }

        // Build RHS: rhs[:,j] = sum_i [ C_{k+i}^T * gammaC_i * Omega_{k+i}[:,j]
        //                             + G_{k+i}^T * gammaG_i * Omega_{k+i}[:,j] ]
        // Each history slot i uses its own C and G matrices from trajectory_[k+i].
        DenseMatrix<double> rhs(n, n, DenseMatrix<double>::Major::Column);
        Vector<double> om_col(n);
        Vector<double> rhs_col(n);

        Int histSize = static_cast<Int>(omegaHist.size());
        for (Int i = 0; i < histSize; i++) {
            if (k + i >= nSteps) break;
            const StepRecord& futureRec = trajectory_[k + i];
            if (i >= futureRec.order) continue;

            double gC = (i < (Int)futureRec.gammaC.size()) ? futureRec.gammaC[i] : 0.0;
            double gG = (i < (Int)futureRec.gammaG.size()) ? futureRec.gammaG[i] : 0.0;

            DenseMatrix<double>& Om = omegaHist[i];

            if (gC != 0.0)
                std::copy(futureRec.cData.begin(), futureRec.cData.end(), scratchC.axData());
            if (gG != 0.0)
                std::copy(futureRec.gData.begin(), futureRec.gData.end(), scratchG.axData());

            for (decltype(n) j = 0; j < n; j++) {
                for (decltype(n) row = 0; row < n; row++) om_col[row] = Om.at(row, j);
                if (gC != 0.0) {
                    if (!scratchC.tproduct(om_col.data(), rhs_col.data())) {
                        errors.push(PssTranCTProductFailed{k, i});
                        return false;
                    }
                    for (decltype(n) row = 0; row < n; row++) rhs.at(row, j) += gC * rhs_col[row];
                }
                if (gG != 0.0) {
                    if (!scratchG.tproduct(om_col.data(), rhs_col.data())) {
                        errors.push(PssTranGTProductFailed{k, i});
                        return false;
                    }
                    for (decltype(n) row = 0; row < n; row++) rhs.at(row, j) += gG * rhs_col[row];
                }
            }
        }

        // Solve A_k^T * Omega_k = rhs (overwrites rhs with solution)
        if (!scratchASolver.tsolve(rhs.data().data(), static_cast<MatrixEntryIndex>(n), errors)) {
            errors.push(PssTranTSolveBlockFailed{k});
            return false;
        }

        // Push Omega_k to history
        DenseMatrix<double> omegaSnap(rhs);
        omegaHist.push_front(std::move(omegaSnap));

        // Trim history to depth order+1
        while (static_cast<Int>(omegaHist.size()) > maxLMSOrder + 1) omegaHist.pop_back();
    }

    // Omega_0 is the last computed value
    Omega = omegaHist.front();
    return true;
}

void PssTranCore::enableTdJacobianCapture(double period, int N, bool noise) {
    tdJacPoints = N;
    if (N>0) {
        tdJacPeriod = period;
        tdNoise = noise;
        tdJacPos = 0;
        tdJacTime = 0.0;
        auto nnz = jacobian.nnz();
        tdJacG.assign(tdJacPoints*nnz, 0);
        tdJacC.assign(tdJacPoints*nnz, 0);
        tdJacTimes.assign(tdJacPoints, 0);
        if (noise) {
            auto nSlots = circuit.noiseModulationSlotsCount();
            tdNoiseModulation.assign(tdJacPoints*nSlots, 0);
            tdNoiseExponent.assign(nSlots, 0);
        }
        jacSamplesCollectionEnabled = true;
    }
}

void PssTranCore::interpolateTdSamples() {
    auto nnz = jacobian.nnz();
    size_t nSlots = tdNoise ? tdNoiseModulation.size()/tdJacPoints : 0;
    // Slot k needs only raw data from slots <=k, so going backward works in place
    for(int k=tdJacPoints-1; k>0; k--) {
        double t = tdJacPeriod/tdJacPoints*k;
        double tHi = tdJacTimes[k];
        if (std::abs(tHi-t)>timeRelativeTolerance*std::max(tHi, t)) {
            // Last sample at or before t, slots of a reused sample are skipped
            int lo = k-1;
            while (tdJacTimes[lo]>t) {
                lo--;
            }
            double w = (t-tdJacTimes[lo])/(tHi-tdJacTimes[lo]);
            for(decltype(nnz) i=0; i<nnz; i++) {
                tdJacC[nnz*k + i] = (1-w)*tdJacC[nnz*lo + i] + w*tdJacC[nnz*k + i];
                tdJacG[nnz*k + i] = (1-w)*tdJacG[nnz*lo + i] + w*tdJacG[nnz*k + i];
            }
            for(size_t s=0; s<nSlots; s++) {
                tdNoiseModulation[s*tdJacPoints + k] = (1-w)*tdNoiseModulation[s*tdJacPoints + lo] + w*tdNoiseModulation[s*tdJacPoints + k];
            }
        }
        tdJacTimes[k] = t;
    }
}

void PssTranCore::enableTrajectoryCapture() {
    captureTrajectory_ = true;
    trajectory_.clear();
}

// ----------------------------------------------------------------
// computePsiT
// ----------------------------------------------------------------
bool PssTranCore::computePsiT(ErrorConsumer& errors) {
    auto n = circuit.unknownCount();
    psiCurrent_.assign(n, 0.0);

    if (!phiValid_) {
        errors.push(PssTranNoAcceptedSteps{});
        return false;
    }

    // Coefficient sensitivities to h_{N-1} (the last step's size), using the
    // generic any-order/any-method formulae of numint.md - not the BDF1/
    // trapezoidal closed forms pss.md derives only as illustrative special
    // cases. A fresh copy of TranCore's own integCoeffs is made here, once,
    // because computeSensitivities()/scaleDifferentiatorSensitivities()
    // mutate it and getIntegCoeffs() only hands out a const reference; the
    // live object itself stays valid and unchanged for this same step
    // until the next run(), so nothing here depends on the (possibly
    // since-mutated) live transient timestep history.
    IntegratorCoeffs ic = getIntegCoeffs();
    if (!ic.computeSensitivities(lastStepH_) || !ic.scaleDifferentiatorSensitivities(lastStepH_)) {
        errors.push(PssTranPsiSensitivityFailed{});
        return false;
    }

    const auto& aSens   = ic.aScaledSens();
    const auto& bSens   = ic.bScaledSens();
    double      aM1Sens = ic.leadingCoeffSens();

    // d(qdot_N)/d(h_{N-1}) at fixed x_N (pss.md, "Computing Psi_T"), expressed
    // in terms of the codebase's own scaled coefficients: aScaledSens_/
    // bScaledSens_ already are d(aScaled_)/dh_{N-1}, d(bScaled_)/dh_{N-1}
    // (verified by scaleDifferentiatorSensitivities()'s own finite-difference
    // self-test, checkDiffSens() in coretrancoef.cpp), so no separate
    // un-differentiated bScaled term or extra h_{N-1} factor belongs here:
    //   leading_'*q_N + sum_i aScaled_'[i]*q_{N-1-i} + sum_i bScaled_'[i]*qdot_{N-1-i}
    // qHist_.at(0) / qDotHist_.at(0) are q_N / qdot_N; at(p+1) is
    // q_{N-1-p} / qdot_{N-1-p} - exactly the indexing the formula needs.
    psiTrhs_.assign(n, 0.0);
    VectorView(psiTrhs_).scaledVector(VectorView(qHist_.at(0), 1, n, 1), aM1Sens);
    for (Int p = 0; p < (Int)aSens.size(); p++) {
        VectorView(psiTrhs_).addScaled(VectorView(qHist_.at(p + 1), 1, n, 1), aSens[p]);
    }
    for (Int p = 0; p < (Int)bSens.size(); p++) {
        VectorView(psiTrhs_).addScaled(VectorView(qDotHist_.at(p + 1), 1, n, 1), bSens[p]);
    }

    // Psi_T = -J_N^{-1} * d(qdot_N)/d(h_{N-1})   (J_N = lastAlr_, already
    // factored from the last accepted step's Newton solve)
    if (!lastAlrSolver_->solve(psiTrhs_.data(), errors)) {
        errors.push(PssTranPsiSolveFailed{});
        return false;
    }
    VectorView(psiCurrent_).scaledVector(VectorView(psiTrhs_), -1.0);

    return true;
}

// ----------------------------------------------------------------
// PSS rawfile output
// ----------------------------------------------------------------

// Override to change the output file name
bool PssTranCore::initializeOutputs(Id name, ErrorConsumer& errors) {
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (!outfile) {
        outfile = std::make_unique<OutputRawfile>(
            name, outputSources,
            (circuit.simulatorOptions().core().rawfile==SimulatorOptions::rawfileBinary ? OutputRawfile::Flags::Binary : OutputRawfile::Flags::None) |
                OutputRawfile::Flags::Padded);
        outfile->setTitle(circuit.title());
        auto& options = circuit.simulatorOptions().core();
        auto method = std::string(options.tran_method);
        if (
            options.tran_method==TranCore::methodGear || 
            options.tran_method==TranCore::methodBDF ||
            options.tran_method==TranCore::methodAM
        ) {
            method += std::to_string(options.tran_maxord);
        }
        outfile->setPlotname("Periodic Steady State " + method);
    }
    if (!outfile->prologue(errors)) {
        return false;
    }
    return true;
}

} // namespace NAMESPACE
