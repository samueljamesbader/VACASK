#include "coretran.h"
#include "an.h"
#include "simulator.h"
#include "tdnzohwhite.h"
#include "tdnzohflicker.h"
#include "tdnsdewhite.h"
#include "tdnsdeflicker.h"
#include "common.h"
#include "densematrix.h"
#include <filesystem>
#include <algorithm>

namespace NAMESPACE {

// Application of general implicit integration formulae
// 
// q(t_k)       ... terminal's reactive residual at t_k
// qdot(t_k)    ... time derivative of terminal's reactive residual at t_k (current at t_k)
// x_k          ... circuit solution at t_k
// h_k = t_{k+1} - t_k .. timestep to new timepoint
// 
// Value of reactive residual's time derivative at t_{k+1}
//   qdot(t_{k+1}) = 
//       1 / (h_k b_{-1}) * q(t_{k+1})                 // nonlinear function of new solution
//     - sum_{i=0}^{numX-1} a_i/(h_k b_{-1}) * q_{k-i} // past values of node's reactive residual
//     - sum_{i=0}^{numXdot-1} b_i/b_{-1} * qdot_{k-i} // past values of node's reactive residual's time derivative
//
// Superscripts
//   j   .. solution of previous NR iteration (known)
//   j+1 .. solution of current NR iteration (to be solved for)
// 
// Contribution of reactive residual of a terminal at t_{k+1} in iteration j+1 of NR algorithm
//   i_{k+1}^{j+1} = 
//       1 / (h_k b_{-1}) * q(x_{k+1}^{j+1})           // nonlinear function of new solution
//     - sum_{i=0}^{numX-1} a_i/(h_k b_{-1}) * q_{k-i} // past values of node's reactive residual
//     - sum_{i=0}^{numXdot-1} b_i/b_{-1} * qdot_{k-i} // past values of node's reactive residual's time derivative
//
// di |                   1      dq |
// -- |             = ---------- -- |               reactive Jacobian contribution to matrix of coefficients
// dx | t_{k+1}, j    h_k b_{-1} dx | t_{k+1}, j
//                    \________/ \_____________/
//                         |            |
//                         |      reactive Jacobian
//                         |     
//                     alpha in load_jacobian_react() and load_jacobian_tran()

// TODO: proper Brownian bridge in SDE transient noise
//       enforce strong convergence of the SDE solver

/*
// Solution of I-L circuit, sinusoidal excitation current, V0=0.5, f=50
double globalDbg[][2] = { // time v
{ 0.000000e+00,	 0.000000e+00 },	
{ 2.500000e-05,	 1.570780e-01 },	
{ 2.560286e-05,	 1.570747e-01 },	
{ 2.615840e-05,	 1.570744e-01 },	
{ 2.726947e-05,	 1.570738e-01 },	
{ 2.949161e-05,	 1.570730e-01 },	
{ 3.393589e-05,	 1.570706e-01 },	
{ 4.282445e-05,	 1.570657e-01 },	
{ 6.060157e-05,	 1.570517e-01 },	
{ 9.615581e-05,	 1.570107e-01 },	
{ 1.672643e-04,	 1.568731e-01 },	
{ 3.094813e-04,	 1.563796e-01 },	
{ 5.094813e-04,	 1.551326e-01 },	
{ 7.094813e-04,	 1.532346e-01 },	
{ 9.094813e-04,	 1.507706e-01 },	
{ 1.109481e-03,	 1.476730e-01 },	
{ 1.309481e-03,	 1.440312e-01 },	
{ 1.509481e-03,	 1.397823e-01 },	
{ 1.709481e-03,	 1.350204e-01 },	
{ 1.909481e-03,	 1.296869e-01 },	
{ 2.109481e-03,	 1.238804e-01 },	
{ 2.309481e-03,	 1.175462e-01 },	
{ 2.509481e-03,	 1.107869e-01 },	
{ 2.709481e-03,	 1.035516e-01 },	
{ 2.909481e-03,	 9.594633e-02 },	
{ 3.109481e-03,	 8.792374e-02 },	
{ 3.309481e-03,	 7.959282e-02 },	
{ 3.509481e-03,	 7.090912e-02 },	
{ 3.709481e-03,	 6.198423e-02 },	
{ 3.909481e-03,	 5.277607e-02 },	
{ 4.109481e-03,	 4.339827e-02 },	
{ 4.309481e-03,	 3.381055e-02 },	
{ 4.509481e-03,	 2.412805e-02 },	
{ 4.709481e-03,	 1.431167e-02 },	
{ 4.909481e-03,	 4.477461e-03 },	
{ 5.109481e-03,	-5.413069e-03 },	
{ 5.309481e-03,	-1.524358e-02 },	
{ 5.509481e-03,	-2.505259e-02 },	
{ 5.709481e-03,	-3.472408e-02 },	
{ 5.909481e-03,	-4.429717e-02 },	
{ 6.109481e-03,	-5.365680e-02 },	
{ 6.309481e-03,	-6.284331e-02 },	
{ 6.509481e-03,	-7.174316e-02 },	
{ 6.709481e-03,	-8.039853e-02 },	
{ 6.909481e-03,	-8.869795e-02 },	
{ 7.109481e-03,	-9.668597e-02 },	
{ 7.309481e-03,	-1.042538e-01 },	
{ 7.509481e-03,	-1.114488e-01 },	
{ 7.709481e-03,	-1.181653e-01 },	
{ 7.909481e-03,	-1.244541e-01 },	
{ 8.109481e-03,	-1.302131e-01 },	
{ 8.309481e-03,	-1.354969e-01 },	
{ 8.509481e-03,	-1.402072e-01 },	
{ 8.709481e-03,	-1.444029e-01 },	
{ 8.909481e-03,	-1.479901e-01 },	
{ 9.109481e-03,	-1.510318e-01 },	
{ 9.309481e-03,	-1.534388e-01 },	
{ 9.509481e-03,	-1.552790e-01 },	
{ 9.709481e-03,	-1.564677e-01 },	
{ 9.909481e-03,	-1.570775e-01 },	
{ 1.010948e-02,	-1.570287e-01 },	
{ 1.030948e-02,	-1.563989e-01 },	
{ 1.050948e-02,	-1.551132e-01 },	
{ 1.070948e-02,	-1.532540e-01 },	
{ 1.090948e-02,	-1.507513e-01 },	
{ 1.110948e-02,	-1.476923e-01 },	
{ 1.130948e-02,	-1.440118e-01 },	
{ 1.150948e-02,	-1.398016e-01 },	
{ 1.170948e-02,	-1.350010e-01 },	
{ 1.190948e-02,	-1.297063e-01 },	
{ 1.210948e-02,	-1.238610e-01 },	
{ 1.230948e-02,	-1.175656e-01 },	
{ 1.250948e-02,	-1.107675e-01 },	
{ 1.270948e-02,	-1.035709e-01 },	
{ 1.290948e-02,	-9.592698e-02 },	
{ 1.310948e-02,	-8.794309e-02 },	
{ 1.330948e-02,	-7.957347e-02 },	
{ 1.350948e-02,	-7.092847e-02 },	
{ 1.370948e-02,	-6.196489e-02 },	
{ 1.390948e-02,	-5.279541e-02 },	
{ 1.410948e-02,	-4.337893e-02 },	
{ 1.430948e-02,	-3.382990e-02 },	
{ 1.450948e-02,	-2.410870e-02 },	
{ 1.470948e-02,	-1.433101e-02 },	
{ 1.490948e-02,	-4.458116e-03 },	
{ 1.510948e-02,	 5.393724e-03 },	
{ 1.530948e-02,	 1.526293e-02 },	
{ 1.550948e-02,	 2.503325e-02 },	
{ 1.570948e-02,	 3.474342e-02 },	
{ 1.590948e-02,	 4.427783e-02 },	
{ 1.610948e-02,	 5.367614e-02 },	
{ 1.630948e-02,	 6.282397e-02 },	
{ 1.650948e-02,	 7.176251e-02 },	
{ 1.670948e-02,	 8.037918e-02 },	
{ 1.690948e-02,	 8.871729e-02 },	
{ 1.710948e-02,	 9.666662e-02 },	
{ 1.730948e-02,	 1.042731e-01 },	
{ 1.750948e-02,	 1.114294e-01 },	
{ 1.770948e-02,	 1.181846e-01 },	
{ 1.790948e-02,	 1.244347e-01 },	
{ 1.810948e-02,	 1.302324e-01 },	
{ 1.830948e-02,	 1.354775e-01 },	
{ 1.850948e-02,	 1.402266e-01 },	
{ 1.870948e-02,	 1.443836e-01 },	
{ 1.890948e-02,	 1.480094e-01 },	
{ 1.910948e-02,	 1.510125e-01 },	
{ 1.930948e-02,	 1.534582e-01 },	
{ 1.950948e-02,	 1.552596e-01 },	
{ 1.970948e-02,	 1.564870e-01 },	
{ 1.990948e-02,	 1.570581e-01 },	
{ 2.010948e-02,	 1.570481e-01 },	
{ 2.030948e-02,	 1.563796e-01 },	
{ 2.050948e-02,	 1.551326e-01 },	
{ 2.070948e-02,	 1.532346e-01 },	
{ 2.090948e-02,	 1.507706e-01 },	
{ 2.110948e-02,	 1.476730e-01 },	
{ 2.130948e-02,	 1.440312e-01 },	
{ 2.150948e-02,	 1.397823e-01 },	
{ 2.170948e-02,	 1.350204e-01 },	
{ 2.190948e-02,	 1.296869e-01 },	
{ 2.210948e-02,	 1.238804e-01 },	
{ 2.230948e-02,	 1.175462e-01 },	
{ 2.250948e-02,	 1.107869e-01 },	
{ 2.270948e-02,	 1.035516e-01 },	
{ 2.290948e-02,	 9.594633e-02 },	
{ 2.310948e-02,	 8.792374e-02 },	
{ 2.330948e-02,	 7.959282e-02 },	
{ 2.350948e-02,	 7.090912e-02 },	
{ 2.370948e-02,	 6.198423e-02 },	
{ 2.390948e-02,	 5.277607e-02 },	
{ 2.410948e-02,	 4.339827e-02 },	
{ 2.430948e-02,	 3.381055e-02 },	
{ 2.450948e-02,	 2.412805e-02 },	
{ 2.470948e-02,	 1.431167e-02 },	
{ 2.490948e-02,	 4.477461e-03 },	
{ 2.510948e-02,	-5.413069e-03 },	
{ 2.530948e-02,	-1.524358e-02 },	
{ 2.550948e-02,	-2.505259e-02 },	
{ 2.570948e-02,	-3.472408e-02 },	
{ 2.590948e-02,	-4.429717e-02 },	
{ 2.610948e-02,	-5.365680e-02 },	
{ 2.630948e-02,	-6.284331e-02 },	
{ 2.650948e-02,	-7.174316e-02 },	
{ 2.670948e-02,	-8.039853e-02 },	
{ 2.690948e-02,	-8.869795e-02 },	
{ 2.710948e-02,	-9.668597e-02 },	
{ 2.730948e-02,	-1.042538e-01 },	
{ 2.750948e-02,	-1.114488e-01 },	
{ 2.770948e-02,	-1.181653e-01 },	
{ 2.790948e-02,	-1.244541e-01 },	
{ 2.810948e-02,	-1.302131e-01 },	
{ 2.830948e-02,	-1.354969e-01 },	
{ 2.850948e-02,	-1.402072e-01 },	
{ 2.870948e-02,	-1.444029e-01 },	
{ 2.890948e-02,	-1.479901e-01 },	
{ 2.910948e-02,	-1.510318e-01 },	
{ 2.930948e-02,	-1.534388e-01 },	
{ 2.950948e-02,	-1.552790e-01 },	
{ 2.970948e-02,	-1.564677e-01 },	
{ 2.990948e-02,	-1.570775e-01 },	
{ 3.000000e-02,	-1.570395e-01 },	
};
int nGlobalDbg = sizeof(globalDbg)/(sizeof(double)*2);
*/

// breakpoint
// - in future
// - forces a point, discontinuity(1)
// - breakpoints close together are merged
// - track previous and next breakpoint
// - at least fbr points between consecutive breakpoints
// - used for signal corners that are known in advance TODO
//
// bound_step
// - bounds a step
// - no discontinuity
// - forces a point in most cases if applied consistently
// - used by Verilog-A, also used for PSS timepoint forcing during recording of Jacobians
// - if next point close to a breakpoint, cut step TODO
// - if small, ignore TODO
//
// discontinuity
// - reduces order to 1
// - if points count since last discontinuity are <3, reject, cut timestep
//   goal is to have 3 points: previous discontinuity, intermediate point, next discontinuity
//   TODO
//
// Order
// - solve
// - optional final step evaluation
// - accept()
// - postAccept()
//   - returns bound_step
// Breakpoint and discontinuity are not allowed in accept() and postAccept() 
// because the point is already accepted and timestep cannot be changed/reverted anymore. 

Id TranCore::icmodeOp = Id::createStatic("op");
Id TranCore::icmodeUic = Id::createStatic("uic"); 
Id TranCore::noiseZoh = Id::createStatic("zoh"); 
Id TranCore::noiseSde = Id::createStatic("sde"); 

TranParameters::TranParameters() {
    // Turn off output for op analysis
    opParams.write = 0; 
    icmode = TranCore::icmodeOp;
    // SDE is based in stochastic DEs, but ZOH is faster and uses less memory
    noisemode = TranCore::noiseZoh;
}

template<> int Introspection<TranParameters>::setup() {
    registerMember(step);
    registerMember(stop);
    registerMember(start);
    registerMember(maxstep);
    registerMember(icmode);
    registerMember(noiseseed);
    registerMember(noisescale);
    registerMember(noisefmax);
    registerMember(noisefmin);
    registerMember(noisemode);
    registerMember(oversample);
    registerMember(rampfrac);
    registerMember(noisebreak);
    registerNamedMember(opParams.nodeset, "nodeset");
    registerNamedMember(opParams.solver, "opsolver");
    registerMember(ic);
    registerMember(store);
    registerMember(write);
    
    return 0;
}
instantiateIntrospection(TranParameters);


TranCore::TranCore(
    OutputDescriptorResolver& parentResolver, TranParameters& params, OperatingPointCore& opCore, 
    Circuit& circuit, CommonData& commons, 
    CSCRealMatrix& jacobian, VectorRepository<double>& opSolution, VectorRepository<double>& solution, 
    VectorRepository<double>& states, 
    DelayLines& delayLines, DelayMatrixBindings<double*>& delayBindings
) : AnalysisCore(parentResolver, circuit, commons), params(params), outfile(nullptr), opCore_(opCore),
    jacobian(jacobian), opSolution(opSolution), solution(solution), states(states),
    nrSolver(circuit, commons, jacobian, states, solution, &delayLines, &delayBindings, timepointHistory_, nrSettings, integCoeffs),
    icForcesSlot(2), delayLines_(delayLines), delayBindings_(delayBindings) {
    // Slots 0 (current) and -1 (future) are used for the NR solver
    // Slots 1, 2, ... correspond to past values (at t_{k}, t_{k-1}, ...)
    // Therefore historyOffset needs to be set to 1 when calling 
    // preparePredictorHistory() and prepareDifferentiatorHistory(). 
    
    // Make another forces slot in opCore_'s solver
    // Slot 0 is for continuation mode forces
    // Slot 1 is for nodeset forces
    // Slot 2 is for ic forces
    opCore_.solver().resizeForces(3);

    // Set analysis type for the initial operating point analysis
    auto& esSystem = opCore_.solver().evalSetup();
    esSystem.staticAnalysis = true;
    esSystem.dcAnalysis = false;
    esSystem.tranAnalysis = true;
}

TranCore::~TranCore() {
    outfile.reset();
}

bool TranCore::addDefaultOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (savesCount==0) {
        return addAllUnknowns(PTSave("default", Id(), Id()), errors);
    }
    return true;
}

bool TranCore::resolveOutputDescriptors(bool strict, ErrorConsumer& errors) {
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
        case OutdTime:
            outputSources.emplace_back(&(nrSolver.evalSetup().time), it->name);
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

bool TranCore::addCoreOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    
    if (!addOutputDescriptor(OutputDescriptor(OutdTime, "time"))) {
        errors.push(CoreAddOutputDescriptor{"time"});
        return false;
    }
    return true;
}

std::tuple<bool, bool> TranCore::preMapping(ErrorConsumer& errors) {
    // Go through ics. Decode, set, and check delta part.
    // No need to check unknowns part because diagonal entries are
    // always allocated by Circuit.
    auto& icParam = params.ic;
    if (icParam.type()==Value::Type::String) {
        // It is a string.
        // Will retrieve DC solution and set it as nodeset.
        // Nothing to do here because DC solutions do not introduce delta foces.
        return std::make_tuple(true, false);
    } else if (icParam.type()==Value::Type::ValueVec) {
        // It is a list
        // Retrieve it and check if we need extra matrix entries
        auto& valVec = icParam.val<ValueVector>();
        auto [ok, needsMapping] = preprocessedIc.set(circuit, valVec, errors);
        if (!ok) {
            errors.push(TranIcPreprocessFailed{});
        }
        return std::make_tuple(ok, needsMapping);
    } else {
        // Unsupported type, signal an error.
        errors.push(TranIcType{});
        return std::make_tuple(false, false);
    }
}

bool TranCore::populateStructures(ErrorConsumer& errors) {
    // Go through node pairs and add entries to sparsity map
    for(auto& pair : preprocessedIc.nodePairs) {
        auto [node1, node2] = pair;
        if (!node1 || !node2) {
            // One of the two nodes was not found, ignore pair
            continue;
        }

        // IC forces are all resistive
        // We need status to collect the error messages from a function that
        // primarily faces the user and communicates through Status. 
        // We wrap the error message in an error class. 
        Status s;
        if (auto [_, ok] = circuit.createJacobianEntry(node1, node2, EntryFlags::Resistive, s); !ok) {
            errors.push(TranIcEntryError{s.message()});
            return false;
        }

        if (auto [_, ok] = circuit.createJacobianEntry(node2, node1, EntryFlags::Resistive, s); !ok) {
            errors.push(TranIcEntryError{s.message()});
            return false;
        }
    }

    return true;
}

bool TranCore::rebuild(ErrorConsumer& errors) {
    // We are using the same Jacobian as operating point analysis

    // Bind Jacobian entries
    // OperatingPointCore has bound the resistive part of the Jacobian
    // Let's bind the reactive part
    if (!circuit.bind(nullptr, Component::Real, std::nullopt, &jacobian, Component::Real, std::nullopt, nullptr, errors)) {
        return false;
    }

    // Delay lines are initialized by op core

    // Clear timpoint history
    timepointHistory_.clear();

    // Prepare NR solver settings
    auto& options = circuit.simulatorOptions().core();
    nrSettings = NRSettings {
        .debug = options.nr_debug, 
        .itlim = options.tran_itl, 
        .itlimCont = options.tran_itl, 
        .convIter = options.nr_conviter, 
        .residualCheck = bool(options.nr_residualcheck),  
        .dampingFactor = options.nr_damping, 
        .matrixCheck = bool(options.matrixcheck), 
        .rhsCheck = bool(options.rhscheck), 
        .solutionCheck = bool(options.solutioncheck)
    };
    // Tran nodesets
    nrSolver.setForcesFactor(0, options.nr_nsforce);
    nrSolver.setForcesFactor(1, options.nr_nsforce);
    // Tran ICs
    nrSolver.setForcesFactor(2, options.nr_force);
    // OP ICs
    opCore_.solver().setForcesFactor(2, options.nr_force);

    // Create Forces from preprocessed initial conditions in opCore's 
    // NR solver force slot 2. 
    // This has to be done now for forces that include delta forces
    // (e.g. user nodesets and ics) because nrSolver.rebuild() 
    // (which is called before nrSolver.run()) requires 
    // nrSolver.forcesList[].deltaIndices() to be set up. 
    // Setting up is done by nrSolver.forces().set(). 
    // We also handle ordinary initial conditions from solution repository. 
    // The enclosing Tran class must first call TranCore::rebuild()
    // and after that OperatingPointCore::rebuild() because the 
    // latter one requires slot 2 to be populated in order to gather 
    // pointers to matrix entries. 
    // opCore_.solver() slot 2 is filled with IC forces collected in OP mode
    // ({"1", "2", 5.0} is treated as a delta force). 
    auto strictforce = circuit.simulatorOptions().core().strictforce; 
    auto& icParam = params.ic;
    if (icParam.type()==Value::Type::String) {
        String& solutionName = icParam.val<String>();
        if (solutionName.length()>0) {
            // Get solution from repository
            auto solPtr = circuit.storedSolution(solutionName);    
            if (!solPtr || solPtr->typeTag()!=OperatingPointCore::solutionTag) {
                // No initial conditions 
                opCore_.solver().forces(2).clear();
                if (params.icmode==icmodeOp) {
                    Simulator::wrn() << "Warning, solution '"+solutionName+"' not found. No initial conditions applied.\n";
                } else {
                    Simulator::wrn() << "Warning, solution '"+solutionName+"' not found. Zero initial conditions applied.\n";
                }
            } else {
                // Initial conditions from solution repository
                // if (!opCore_.solver().forces(2).set(circuit, *solPtr, strictforce)) {
                if (!opCore_.solver().setForces(2, *solPtr, strictforce, errors)) {
                    // Abort on error if strictforce is set (setForces has pushed the detail onto the error stack)
                    if (strictforce) {
                        return false;
                    }
                    Simulator::wrn() << "Warning, setting IC forces from solution '"+solutionName+"' failed.\n";
                    opCore_.solver().forces(2).clear();
                }
            }
        } else {
            // No initial conditions, clear slot
            opCore_.solver().forces(2).clear();
        }
    } else if (icParam.type()==Value::Type::ValueVec) {
        // A list with possibly delta forces
        // Set slot 2, use op mode for setting up initial conditions
        // opCore_ solver slot 2 holds IC forces treated in OP mode 
        // ({"1", "2", 5.0} is treated as a delta force)
        bool uicMode = false;
        if (!opCore_.solver().setForces(2, preprocessedIc, uicMode, strictforce, errors)) {
            // Abort on error if strictforce is set (setForces has pushed the detail onto the error stack)
            if (strictforce) {
                return false;
            }
            Simulator::wrn() << "Warning, setting IC forces failed.\n";
            opCore_.solver().forces(2).clear();
        }
    } else {
        // Error
        errors.push(TranIcType{});
        return false;
    }

    // Rebuild transient NR solver structures
    if (!nrSolver.rebuild(circuit.unknownCount(), errors)) {
        errors.push(TranNrRebuildFailed{});
        return false;
    }

    // opCore_'s solver is rebuilt later (done by enclosing class). 

    return true;
}

bool TranCore::initializeOutputs(const std::string& name, ErrorConsumer& errors) {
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
        outfile->setPlotname("Transient Analysis");
    }
    if (!outfile->prologue(errors)) {
        return false;
    }

    return true;
}

bool TranCore::finalizeOutputs(ErrorConsumer& errors) {
    bool ok = true;
    if (outfile) {
        ok = outfile->epilogue(errors);
        outfile.reset();
    }
    
    // Write DC solution to repository if analysis is OK
    if (finished && params.store.length()>0) {
        auto& sol = circuit.newStoredSolution(params.store);
        sol.setTypeTag(OperatingPointCore::solutionTag);
        sol.setNames(circuit);
        sol.setValues(solution.vector());
    }

    return ok;
}

bool TranCore::deleteOutputs(Id name, ErrorConsumer& errors) {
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

bool TranCore::evalAndLoadWrapper(EvalSetup& evalSetup, LoadSetup& loadSetup, ErrorConsumer& errors) {
    if (!circuit.evalAndLoad(commons, &evalSetup, &loadSetup, nullptr, errors)) {
        // Load error
        errors.push(TranEvalAndLoadFailed{});
        if (circuit.simulatorOptions().core().tran_debug>0) {
            Simulator::dbg() << "Evaluation error.\n";
        }
        return false;
    }
    
    // Handle abort right now, finish and stop are handled outside NR loop
    if (evalSetup.data.requests.abort) {
        if (circuit.simulatorOptions().core().tran_debug>0) {
            Simulator::dbg() << "Abort requested during evaluation.\n";
        }
        return false;
    }

    // By default ignore Finish and Stop. Will be handled in timestep loop. 
    // Outside timestep loop they are ignored. 
    
    return true;
}

Id TranCore::methodAM = Id::createStatic("am");
Id TranCore::methodBDF = Id::createStatic("bdf");
Id TranCore::methodGear = Id::createStatic("gear");
Id TranCore::methodEuler = Id::createStatic("euler");
Id TranCore::methodTrapezoidal = Id::createStatic("trap");
Id TranCore::methodBDF2 = Id::createStatic("bdf2");
Id TranCore::methodGear2 = Id::createStatic("gear2");

std::tuple<bool, size_t, size_t, size_t> TranCore::countNoiseSources(ErrorConsumer& errors) const {
    // Count white and flicker noise sources
    // Device/model/instance loops
    // Must traverse in exactly the same order each time at noise load. 
    size_t nWhite = 0;
    size_t nFlicker = 0;
    size_t maxNsCount = 0;
    auto ndev = circuit.deviceCount();
    for(decltype(ndev) idev=0; idev<ndev; idev++) {
        auto dev = circuit.device(idev);
        auto nmod = dev->modelCount();
        for(decltype(nmod) imod=0; imod<nmod; imod++) {
            auto mod = dev->model(imod);
            auto ninst = mod->instanceCount();
            for(decltype(ninst) iinst=0; iinst<ninst; iinst++) {
                auto inst = mod->instance(iinst);
                // Noise source count
                auto nsCount = inst->noiseSourceCount();
                if (nsCount<=0) {
                    continue;
                }
                if (nsCount>maxNsCount) {
                    maxNsCount = nsCount;
                }
                // Go through noise sources
                for(decltype(nsCount) ins=0; ins<nsCount; ins++) {
                    auto nstype = inst->noiseSourceType(ins);
                    switch (nstype) {
                        case NoiseType::White:
                            nWhite++;
                            break;
                        case NoiseType::Flicker:
                            nFlicker++;
                            break;
                        case NoiseType::Table:
                            errors.push(TranTableNoiseNotSupported(inst->name(), inst->noiseSourceName(ins)));
                            return std::make_tuple(false, 0, 0, 0);
                    }
                }
            }
        }
    }

    return std::make_tuple(true, nWhite, nFlicker, maxNsCount);
}

CoreCoroutine TranCore::coroutine(bool continuePrevious, ErrorConsumer& errors) {

    const double pi = std::numbers::pi;

    auto& options = circuit.simulatorOptions().core();
    auto debug = options.tran_debug;

    auto n = circuit.unknownCount();

    // Final step evaluation before finishing, if enabled and any instance needs it
    // finish is true if the analysis ends because $finish was requested
    auto finalStepOk = [&](double t, double dt, bool finish) {
        if (!(
                (finalStepGate==FinalStepGate::Yes) ||
                (finalStepGate==FinalStepGate::OnFinish && finish)
            ) ||
            !circuit.checkFlags(Circuit::Flags::GatedGlobalEvents) || !circuit.checkFlags(Circuit::Flags::FinalStep)
        ) {
            return true;
        }
        auto [ok, aborted] = finalEvaluation(t, dt, errors);
        return ok && !aborted;
    };

    Int maxOrder;
    Int order;

    finished = false;

    // Scale sample history storage - this time we need it
    delayLines_.prepareHistory();
    
    std::stringstream ss;
    ss << std::scientific << std::setprecision(15);

    // Check parameters
    if (params.stop<0) {
        errors.push(TranTstopNegative{});
        co_yield CoreState::Aborted;
        co_return;
    }

    // Recording start must be before stop, unless stop is 0
    if (params.start>=params.stop && params.stop>0) {
        errors.push(TranTstartAfterStop{});
        co_yield CoreState::Aborted;
        co_return;
    }

    if (params.maxstep<0) {
        errors.push(TranMaxstepNegative{});
        co_yield CoreState::Aborted;
        co_return;
    }

    // Set up integration method
    if (options.tran_method == methodAM) {
        maxOrder = options.tran_maxord;
        integCoeffs.setMethod(IntegratorCoeffs::Method::AdamsMoulton, maxOrder, options.tran_xmu);
    } else if (options.tran_method == methodBDF || options.tran_method == methodGear) {
        maxOrder = options.tran_maxord;
        integCoeffs.setMethod(IntegratorCoeffs::Method::BDF, maxOrder, options.tran_xmu);
    } else if (options.tran_method == methodEuler) {
        maxOrder = 1;
        integCoeffs.setMethod(IntegratorCoeffs::Method::AdamsMoulton, maxOrder, options.tran_xmu);
    } else if (options.tran_method == methodTrapezoidal) {
        maxOrder = 2;
        integCoeffs.setMethod(IntegratorCoeffs::Method::AdamsMoulton, maxOrder, options.tran_xmu);
    } else if (options.tran_method == methodBDF2 || options.tran_method == methodGear2) {
        maxOrder = 2;
        integCoeffs.setMethod(IntegratorCoeffs::Method::BDF, maxOrder, options.tran_xmu);
    } else {
        errors.push(TranMethodUnknown{options.tran_method});
        co_yield CoreState::Aborted;
        co_return;
    }

    // Transient noise, check parameters, prepare analysis
    double noiseStepLimit = 0;
    double noisefmax = params.noisefmax;
    double noisefmin = params.noisefmin;
    
    // Do not compute noise contribution to the solution by default
    bool computeNoiseContribution = false;

    if (noisefmax) {
        // Check noise mode
        if (params.noisemode!=noiseZoh && params.noisemode!=noiseSde) {
            errors.push(TranNoiseModeUnknown{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // Check noisefmax
        if (noisefmax<0) {
            errors.push(TranNoisefmaxNegative{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // Check oversample
        double oversampling = params.oversample;
        if (oversampling<1) {
            errors.push(TranOversampleTooSmall{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // Check rampfrac
        if (params.rampfrac<0 || params.rampfrac>1) {
            errors.push(TranRampfracOutOfRange{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // Noise sample rate is 2*fmax*oversample
        // The fastest row changes on average every 2*noiseStepLimit seconds. 
        auto fsampling = 2*noisefmax*oversampling;
        noiseStepLimit = 1/fsampling;

        // Default noisefmin
        if (!noisefmin) {
            noisefmin = noisefmax/1e3;
        }

        // Check noisefmin
        if (noisefmin>=noisefmax) {
            errors.push(TranNoisefminTooHigh{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // Seed random generator
        randomGenerator.seed(params.noiseseed);
        
        // Count noise sources, get maximal number of sources per instance
        auto [countOk, nWhite, nFlicker, maxNsCount] = countNoiseSources(errors); 
        if (!countOk) {
            co_yield CoreState::Aborted;
            co_return;
        }
        
        if (params.noisemode==noiseZoh) {
            // Compute number of VM rows for ZOH flicker noise generator
            // First row changes with average rate fmax*oversample/2 because p=0.5. 
            // Its corner frequency fc/fs = p/(2 pi) so fc = fs/(4 pi) ~ fs/12
            // With oversampling rate 6 the corner will be approximately at fmax. 
            // Add extra octaves (rows)
            auto fcorner2 = fsampling/(4*pi);
            // Number of rows is number of octaves + tran_extraoct
            auto krange = int(std::ceil(std::log(fcorner2/noisefmin)/std::log(2)));
            auto k = options.tran_extraoct + krange;
            auto ktune = k;
            if (k>63) {
                // Too many rows
                errors.push(TranNoiseRowsExceeded{});
                co_yield CoreState::Aborted;
                co_return;
            }

            // k above 52 does not make sense (exceeds double precision)
            
            if (options.tran_noisedebug) {
                Simulator::dbg() << "Transient noise setup, ZOH mode\n";
                Simulator::dbg() << "  fmin:      " << noisefmin << "\n";
                Simulator::dbg() << "  fmax:      " << noisefmax << "\n";
                Simulator::dbg() << "  fcorner1:  " << fcorner2/std::pow(2, k) << "\n";
                Simulator::dbg() << "  fcorner2:  " << fcorner2 << "\n";
                Simulator::dbg() << "  fsampling: " << fsampling << "\n";
                Simulator::dbg() << "  VM rows:   " << k << "\n";
            }
            
            // Initialize time domain white noise block
            auto wb = new TimeDomainZohWhiteNoise<std::mt19937_64>(params.rampfrac);
            wb->reset(0.0, noiseStepLimit, nWhite, 1);
            wb->setDebug(options.tran_noisedebug);
            whiteBlock.reset(wb);

            // Initialize time domain flicker noise block
            auto fb = new TimeDomainZohFlickerNoise<std::mt19937_64>(params.rampfrac);
            fb->reset(0.0, noiseStepLimit, nFlicker, 1, k);
            fb->resetOptimizer(fsampling, params.rampfrac, noisefmax/std::pow(2, ktune), noisefmax, 10);
            fb->setDebug(options.tran_noisedebug);
            flickerBlock.reset(fb);
        } else {
            // Compute number of Lorentzians for flicker noise in SDE mode
            // Corner frequency of first Lorentzian is at fmax
            auto krange = int(std::ceil(std::log(noisefmax/noisefmin)/std::log(2)));
            auto k = options.tran_extraoct + krange;
            auto ktune = k;

            if (options.tran_noisedebug) {
                Simulator::dbg() << "Transient noise setup, SDE mode\n";
                Simulator::dbg() << "  fmin:        " << noisefmin << "\n";
                Simulator::dbg() << "  fmax:        " << noisefmax << "\n";
                Simulator::dbg() << "  fsampling:   " << fsampling << "\n";
                Simulator::dbg() << "  Lorentzians: " << k << "\n";
            }

            // Initialize time domain white noise block
            auto wb = new TimeDomainSdeWhiteNoise<std::mt19937_64>();
            wb->reset(0.0, nWhite, 1);
            wb->setDebug(options.tran_noisedebug);
            whiteBlock.reset(wb);

            // Initialize time domain flicker noise block
            auto fb = new TimeDomainSdeFlickerNoise<std::mt19937_64>();
            fb->reset(0.0, nFlicker, 1, k, noisefmax);
            fb->resetOptimizer(noisefmax/std::pow(2, ktune), noisefmax, 10);
            fb->setDebug(options.tran_noisedebug);
            flickerBlock.reset(fb);
            
            // Decide if wee need noise contribution
            computeNoiseContribution = true;
            noiselessSolution.resize(n+1);
        }
        // Tell NR solver we want transient noise
        nrSolver.enableTransientNoise(*whiteBlock.get(), *flickerBlock.get(), maxNsCount, params.noisescale);
    } else {
        // Tell NR solver we don't want transient noise
        nrSolver.disableTransientNoise();
    }

    // If evalnoise is set to true, enable noise evaluation is NR solver
    // But only noise evaluation, nothing else. 
    // This is used by pnoise for collecting noise modulation. 
    if (params.evalnoise) {
        nrSolver.evalSetup().evaluateNoise = true;
    }
    
    if (progressReporter) {
        progressReporter->setValueFormat(ProgressReporter::ValueFormat::Scientific, 6);
        progressReporter->setValueDecoration("", "s");    
    }
    initProgress(params.stop, 0);
    
    // Set up predictor
    predictorCoeffs.setMethod(IntegratorCoeffs::Method::PolynomialExtrapolation, maxOrder, options.tran_xmu);

    // Make space in history, need two extra slots for NR algorithm when computing future solution
    // Predictor works with solutions
    solution.upsize(predictorCoeffs.pastStatesNeeded()+2, n+1);
    // Integrator works with states
    states.upsize(integCoeffs.pastStatesNeeded()+2, circuit.statesCount());
    // Filtered past solutions (for use with trap ringing filter)
    // Need max(3, past points required by predictor) + last accepted solution
    if (options.tran_trapltefilter) {
        auto filteredSolutionLength = std::max(3, predictorCoeffs.pastStatesNeeded()) + 1;
        filteredSolution.upsize(filteredSolutionLength, n+1);
    }
    
    // Make space in predicted solution and scaled LTE
    predictedSolution.resize(n+1);
    scaledLte.resize(n+1);
    pastTimesteps.upsize(n+1);
    
    // breakPoints.at(1) <= tk < tSolve <= breakPoints.at(0)
    //   Entry 1 ... break points before and including last accepted solution
    //   Entry 0 ... next break point reported at last computed solution (tSolve)
    breakPoints.upsize(3);
    
    // Compute initial solution at t=0
    // Regardless of uic, op analysis is used with ic forcing
    // Solve OP analysis, in continuation mode old solution is used for starting NR iteration
    // via old solution when topologies match or nodesets (temporary forces) when topologies 
    // do not match. 
    tk = 0.0; 
    nrSolver.evalSetup().time = tk;
    // At t=0 dt=0
    nrSolver.evalSetup().dt = 0.0;
    // Initial step gating. Transient solver runs for t>0, so it never invokes initial step
    nrSolver.evalSetup().initialStep = false;
    nPoints = 0;
    if (params.icmode==icmodeOp) {
        if (debug>0) {
            Simulator::dbg() << "Solving initial conditions with OP analysis.\n";
        }
        // Assume we run op in continuePrevious mode
        auto opContinuePrevious = continuePrevious;
        // Use the OP analysis logic to set up force slots 0 (continuation nodesets)
        // and 1 (user-specified nodesets). Slot 2 contains permanent forces (i.e. 
        // initial condition).
        // If there is at least one ic force, enable them, disable nodesets 
        auto& icForces = opCore_.solver().forces(icForcesSlot);
        if (icForces.empty()) {
            // No ic forces, allow nodesets passed via nodeset parameter
            // continuePrevious mode passed on from transient
            opCore_.enableNodesets(true); 
            // Disable ic forces in opCore_
            opCore_.solver().enableForces(2, false);    
            opCore_.solver().enableForces(icForcesSlot, false);    
        } else {
            // Have ic forces, disable nodesets passed via nodeset parameter
            opCore_.enableNodesets(false);
            // No continuePrevious mode
            opContinuePrevious = false;
            // Enable ic forces in opCore_
            opCore_.solver().enableForces(2, false);    
            opCore_.solver().enableForces(icForcesSlot, true);    
        }
        // Run op analysis
        auto [opOk, opFinish, opStop] = opCore_.run(opContinuePrevious, errors);
        if (!opOk) {
            errors.push(TranOperatingPointFailed{});
            co_yield CoreState::Aborted;
            co_return;
        }
        // Copy solution to transient solution
        solution.vector() = opSolution.vector();
    } else if (params.icmode==icmodeUic) {
        // UIC mode does not invoke OP analysis
        // It justs sets forces with uicMode=true and collects the initial solution
        // from node forces. Forces slot 2 in transient core's solver is disabled by 
        // default. 
        if (debug>0) {
            Simulator::dbg() << "Setting initial conditions.\n";
        }
        // Prepare RHS with values based on ic parameter
        // First, fill slot 2 of transient core's solver with IC forces treated in UIC mode. 
        // UIC mode creates no delta forces and checks for conflicts. 
        // Have to do it here, beacuse ICs that are fine in OP mode may fail in UIC mode 
        // and we don't want to fail in rebuild() if we are using OP mode. 
        // Forces are set in UIC mode. 
        // ({"1", "2", 5.0} is checked for conflicts and incorporated in node forces)
        bool uicMode = true;
        auto strictforce = circuit.simulatorOptions().core().strictforce; 
        
        // First, build the RHS values using force mechanism
        auto& icParam = params.ic;
        if (icParam.type()==Value::Type::ValueVec || usePreprocessedIc) {
            // IC is given as a list of user-defined ICs or 
            // via a pre-built preprocessedIc structure
            if (!nrSolver.setForces(2, preprocessedIc, uicMode, strictforce, errors)) {
                // Abort on error if strictforce is set
                if (strictforce) {
                    errors.push(TranNrSolverFailed{});
                    co_yield CoreState::Aborted;
                }
                Simulator::wrn() << "Warning, setting IC forces failed.\n";
                nrSolver.forces(2).clear();
            }
        } else if (icParam.type()==Value::Type::String) {
            // IC is given as a stored solution
            nrSolver.forces(2).clear();
            String& solutionName = icParam.val<String>();
            if (solutionName.length()>0) {
                // Get solution from repository
                auto solPtr = circuit.storedSolution(solutionName);    
                if (solPtr && solPtr->typeTag()==OperatingPointCore::solutionTag) {
                    if (!nrSolver.setForces(2, *solPtr, strictforce, errors)) {
                        // Abort on error if strictforce is set
                        if (strictforce) {
                            errors.push(TranNrSolverFailed{});
                            co_yield CoreState::Aborted;
                            co_return;
                        }
                        Simulator::wrn() << "Warning, setting IC forces from solution '"+solutionName+"' failed.\n";
                        nrSolver.forces(2).clear();
                    }
                }
            }
        } else {
            // Zero initial condition
            nrSolver.forces(2).clear();
        }
        
        // Copy node forces from transient core's solver slot 2 to solution vector
        auto& iv = nrSolver.forces(2).unknownValue_;
        if (iv.empty()) {
            // Empty forces slot, set to 0
            solution.vector().assign(n+1, 0.0);
        } else {
            solution.vector() = iv;
        }
    } else {
        errors.push(TranIcModeUnknown{});
        co_yield CoreState::Aborted;
        co_return;
    }
    // opCore_.dump(Simulator::dbg()); Simulator::dbg() << "\n";
    nPoints++;

    // Handle delay lines: seed history with the t=0 sample. Without this,
    // the first getSample() call (at the first timepoint after t=0) sees
    // an empty history and falls back to the live (undelayed) value.
    if (circuit.delayHistoryCount()>0) {
        delayLines_.addSample(solution.vector(), tk, timepointHistory_);
    }

    setProgress(0, 0);

    // Initialize reactive residual state of instances
    // Compute next breakpoint
    // Compute maximal frequency
    EvalSetup esInit = {
        .solution = &solution, 
        .states = &states, 

        // OpenVAF-Reloaded generated idt(a,b) computes the correct residual when EnableIntegration is true. 
        // That happens if CALC_REACT_JACOBIAN is set and ANALYSIS_IC is false. 
        .staticAnalysis = false, 
        .dcAnalysis = false, 
        .tranAnalysis = true, 
        .nodesetEnabled = false,
        .icEnabled = false,
        // Initial step gating (t=0)
        .initialStep = initialStep,

        // Resistive Jacobian/residual for PAC and friends; noise only if requested
        .evaluateResistiveJacobian = true, 
        .evaluateReactiveJacobian = true, 
        .evaluateResistiveResidual = true, 
        .evaluateReactiveResidual = true, 
        .evaluateLinearizedResistiveRhsResidual = true, 
        .evaluateLinearizedReactiveRhsResidual = true, 
        .evaluateNoise = false, 
        
        .storeReactiveState = true, 
        
        .computeBoundStep = true, 
        .computeNextBreakpoint = true, 
        .computeMaxFreq = true, 
    };
    LoadSetup lsInit = {
        .states = &states,
        // Seed every delay slot's td / maxDelay at t=0. Runs for both IC modes
        // (OP and UIC); TranNRSolver then loads with firstTimepoint=false and
        // only refreshes variable delays' td from there on.
        .delayLines_ = &delayLines_,
        .firstTimepoint = true,
    };

    // Turn on noise evaluation in esInit
    if (noisefmax || params.evalnoise) {
        esInit.evaluateNoise = true;
    }

    // States will be loaded into the future slot
    // Make a copy of states from OP analysis 
    // in the future slot (-1)
    states.futureVector() = states.vector();
    // Evaluate and load residual and residual derivative in future slot
    // allowBypass is false by default so no bypass takes place
    if (!evalAndLoadWrapper(esInit, lsInit, errors)) {
        // Error was already set in the wrapper
        co_yield CoreState::Aborted;
        co_return;
    }

    // Check for Stop/Finish at t=0 
    // In OP IC mode check opCore_ and esInit
    // In UIC IC mode check only esInit
    bool stopFlag = false;
    bool finishFlag = false;
    // Collect finish/stop from op analysis
    if (params.icmode==icmodeOp) {
        finishFlag |= opCore_.solver().evalSetup().data.requests.finish;
        stopFlag |= opCore_.solver().evalSetup().data.requests.stop;
    }
    // Or with finish/stop from evaluation (reactive residual)
    finishFlag |= esInit.data.requests.finish;
    stopFlag |= esInit.data.requests.stop;
    if (debug>1) {
        if (finishFlag) {
            Simulator::dbg() << "Finish requested during transient analysis initialization.\n";
        }
        if (stopFlag) {
            Simulator::dbg() << "Stop requested during transient analysis initialization.\n";
        }
    }
    // Handle final step if finish requested or tstop=0
    if (finishFlag || params.stop<=0) {
        if (!finalStepOk(0, 0, finishFlag)) {
            // Abort on error in final step
            co_yield CoreState::Aborted;
            co_return;
        }
    }

    // Accept point at t=0 in devices
    if (!circuit.accept(0.0, 0.0)) {
        co_yield CoreState::Aborted;
        co_return;
    }
    
    // Call postAccept for point at t=0
    auto [onTsAcceptOk0, onTsAcceptStepBound0] = postAccept(0.0, 0.0, 1, errors);
    if (!onTsAcceptOk0) {
        co_yield CoreState::Aborted;
        co_return;
    }

    // Write results at t=0, but only if tstart=0
    if (params.start<=0) {
        if (params.write && !Simulator::noOutput() && outfile) {
            if (!outfile->addPoint(errors)) {
                co_yield CoreState::Aborted;
                co_return;
            }
        }
    }

    // Handle stop request
    if (stopFlag) {
        co_yield CoreState::Stopped;
    }

    // Handle finish and params.stop<=0
    if (finishFlag || params.stop<=0) {
        finished = true;
        if (finishFlag) {
            if (debug) {
                Simulator::dbg() << "Ending transient analysis on request.\n";
            }
            co_yield CoreState::Finished;
        } else {
            if (debug) {
                Simulator::dbg() << "Transient analysis finished.\n";
            }
        }
        co_return;
    } 
    
    // First buildNoiseResidual() call just prepares flicker noise coefficients
    // Noise samples are all 0 so the generated residual contribution would also be 0. 
    if (noisefmax) {
        if (!nrSolver.collectNoiseScaling(errors)) {
            co_yield CoreState::Aborted;
            co_return;
        }
    }

    // Clear Converged, Bypassed, and HasDeviceHistory flags
    // to make sure the device history will be initilialized 
    // after the first timepoint is computed. 
    circuit.applyInstanceFlags(
        Instance::Flags::HasDeviceHistory |
        Instance::Flags::OutputConverged |
        Instance::Flags::Bypassed, 
        Instance::NoFlags
    );
    
    // Rotate states -1 and 0 so that future (-1) becomes current (0)
    states.rotate();

    // Set up break points
    // We just accepted solution at tsolve=0. 
    // Therefore t=0 is the first past breakpoint. 
    breakPoints.add(0.0);

    // Retrieve next breakpoint, take into account stop time and start time
    // Ignore breakpoints <=0
    double nextBreakPoint = esInit.data.nextBreakPoint;
    updateBreakPoint(nextBreakPoint, params.stop, 0.0);
    updateBreakPoint(nextBreakPoint, params.start, 0.0);
    // Due to stop time we definitely have a finite break point after 0.0
    breakPoints.add(nextBreakPoint);

    // Need to store last accepted point's boundStep value
    // so that we can apply it when timepoint is rejected
    acceptedBoundStep = esInit.data.boundStep;

    // Initial timestep equals stop time
    auto h0 = params.stop;
    // Limit by step
    if (params.step>0) {
        h0 = std::min(h0, params.step);
    }
    // Limited by maxstep
    if (params.maxstep>0) {
        h0 = std::min(h0, params.maxstep);
    }
    // Limited by transient noise sampling time
    if (noiseStepLimit>0) {
        h0 = std::min(h0, noiseStepLimit);
    }
    // Limit by maxFreq (tran_ffmax*period/2)
    // Maybe get rid of this
    if (options.tran_ffmax>0 && esInit.data.maxFreq>0) { 
        h0 = std::min(h0, options.tran_ffmax/(2*esInit.data.maxFreq));
    }
    // Limit by postAccept() bound
    if (onTsAcceptStepBound0>0) {
        h0 = std::min(h0, onTsAcceptStepBound0);
    }

    // Need to store last accepted point's hmax value
    // so that we can apply it when timepoint is rejected
    acceptedHmax = h0;
    
    // Limit by distance between last and next break point times tran_fbr
    auto breakDelta = breakPoints.at(0) - breakPoints.at(1);
    if (breakDelta>0) {
        h0 = std::min(h0, options.tran_fbr*breakDelta);
    }
    // Limit by initial boundStep
    if (esInit.data.boundStep>0) {
        h0 = std::min(h0, esInit.data.boundStep);
    }

    // Scale by tran_fs
    h0 = options.tran_fs*h0;

    // Set timestep
    auto hk = h0;

    // Compute tSolve as tk + hk, except when tk+hk=breakpoint. 
    // At breakpoints tSolve=breakpoint to avoid rounding errors. 
       
    // Set next timepoint
    auto tSolve = tk+hk;

    // At this point solutiom at t=0 is accepted
    // Advance transient noise generators
    if (noisefmax) {
        auto [ok, changed] = nrSolver.advanceNoise(tSolve, hk, randomGenerator, errors);
        if (!ok) {
            co_yield CoreState::Aborted;
            co_return;
        }
    }

    // Set current algorithm order
    order = 1;
    
    // Predictor and corrector expect t_k (in our case IC) in slot 1
    // Currently IC is in slot 0
    // Advance solution and states by 1 slot so that current (0) becomes t_k slot (1)
    solution.advance(1);
    states.advance(1); 

    // Slots summary: 
    // Slots 1, 2, 3, ... are used for past timepoints
    // Slot 0 is used for the previous solution in the NR loop
    // Slot -1 is used for the next solution in the NR loop
    // Currently IC solution and state are in slot 0
    
    // Timestep loop
    // Number of past points since last discontinuity
    size_t pointsSinceLastDiscontinuity;
    if (params.icmode==icmodeOp) {
        // Initially we have one almost valid past point
        // Operating point incorrectly computes 
        // - the current through a capacitor when it is driven by a voltage source
        // - the voltage across an inductor when it is driven by a current source 
        pointsSinceLastDiscontinuity = 0;
    } else {
        // In UIC mode the first point at t=0 is set from initial conditions 
        // specified by the user and may not be consistent. 
        pointsSinceLastDiscontinuity = 0;
    }

    // Number of consecutive points computed with trapezoidal integration
    size_t trapHistory = 0;
    
    // Initialize maximal past solution and residual contribution
    if (params.icmode==icmodeOp) {
        nrSolver.initializeMaxima(opCore_.solver());
    } else {
        nrSolver.resetMaxima();
    }
    
    while (!finished) {
        // NR will be applied at tSolve
        nrSolver.evalSetup().time = tSolve;
        nrSolver.evalSetup().dt = hk;
        
        if (debug>1) {
            ss.str(""); ss << tSolve;
            Simulator::dbg() << "  Solving at t="+ss.str();
            ss.str(""); ss << hk;
            Simulator::dbg() << " with hk="+ss.str()+"\n";
        }

        // Simulator::dbg() << "tran loop start at=" << solution.position() << "/" << solution.size() 
        //     << " state at=" << states.position() << "/" << states.size() 
        //     << " current data ptr=" << size_t(solution.data()) << "\n";

        // Compute and scale coefficients
        // Coefficients need to be recomputed when 
        // - timestep history changes
        // - current timestep changes
        // Basically this means we have to recompute them at each timestep
        predictorCoeffs.setOrder(order);
        integCoeffs.setOrder(order);
        bool havePredictor = pointsSinceLastDiscontinuity>=predictorCoeffs.minimalPredictorHistory(); // ???
        if (havePredictor && !predictorCoeffs.computeAndScalePredictor(pastTimesteps, hk)) {
            errors.push(TranPredictorFailed{});
            co_yield CoreState::Aborted;
            co_return;
        }
        // Integrator coeffs must be scaled
        if (!integCoeffs.computeAndScaleDifferentiator(pastTimesteps, hk)) {
            errors.push(TranCorrectorFailed{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // Compute predictor, use it to start NR solver
        // Put predicted value in slot 0
        if (!havePredictor) {
            // Not enough points to compute predictor
            // Copy solution at t_k
            predictedSolution = solution.vector(1);
        } else {
            // Prepare history for predictor, first past state is at offset 1 (we are using slots 1, 2, ...)
            if (
                options.tran_trapltefilter && 
                integCoeffs.method()==IntegratorCoeffs::Method::AdamsMoulton && 
                integCoeffs.order()==2
            ) {
                // Use filtered history if we are using trapezoidal algorithm
                predictorCoeffs.preparePredictorHistory(filteredSolution, 1);
            } else {
                predictorCoeffs.preparePredictorHistory(solution, 1);
            }
            // Predict solution
            predictorCoeffs.predict(predictedSolution);
            // for(int i=1; i<=n; i++) {
            //     auto manual = solution.at(1)[i]+(solution.at(1)[i]-solution.at(2)[i])/pastTimesteps.at(0)*hk;
            //     std::cout << i << " " << predictedSolution[i] << " manual " << manual << "\n";
            // }
        }
        
        // Turn off predictor for debugging purposes
        // zero(predictedSolution);
        
        // Initial NR solution and states at t_k go to slot 0
        if (options.tran_predictor) {
            // Use predicted solution
            solution.vector() = predictedSolution;
        } else {
            // Use previous solution
            solution.vector() = solution.vector(1);
        }
        states.vector() = states.vector(1);

        // Prepare differentiator history, first past state is at offset 1 (we are using slots 1, 2, ...)
        integCoeffs.prepareDifferentiatorHistory(states, 1);

        // Solve. A convergence failure here is not fatal - the step is rejected
        // and retried with a smaller timestep - so start from an empty stack and
        // only keep whatever this solve reports.
        errors.clear();
        auto solutionOk = nrSolver.run(true, errors);
        // Simulator::out() << "  Solver iterations: " << nrSolver.iterations() << "\n";
        if (!solutionOk) {
            // Solver failed. Did we have an Abort request? 
            if (nrSolver.checkFlags(TranNRSolver::Flags::Abort)) {
                if (debug>0) {
                    Simulator::dbg() << "Abort requested during evaluation.\n";
                } 
                co_yield CoreState::Aborted;
                co_return;
            }
            // No Abort, solver failed
        }

        // Solution is OK, solve for negative noise contribution
        // computeNoiseContribution can be active only in transient noise analysis
        if (solutionOk && computeNoiseContribution) {
            if (!nrSolver.computeNoiseSolutionContribution(errors)) {
                errors.push(TranNrSolverFailed{});
                co_yield CoreState::Aborted;
                co_return;
            }
            // Compute noiseless solution
            auto& negNoise = nrSolver.noiseSolutionContribution();
            auto& solutionVector = solution.vector();
            
            VectorView solutionView(solutionVector, 1, n, 1);
            VectorView negNoiseView(const_cast<double*>(negNoise.data()), 1, n, 1);
            VectorView noiselessView(noiselessSolution, 1, n, 1);
            noiselessView.vectorPlusScaledVector(solutionView, negNoiseView, 1.0);
            
            noiselessSolution[0] = 0;
        }
        
        if (solutionOk && options.tran_trapltefilter) {
            // Solver success, apply trap ringing filter
            // Do this only if method we were using was trapezoidal
            auto& filteredSolutionVector = filteredSolution.vector();

            // Use noiseless solution for ringing filter if doing transient noise
            auto& solutionVector = (computeNoiseContribution) ? noiselessSolution : solution.vector();
            
            // Ringing filter removes trapezoidal ringing from signal. 
            // The cleaned signal is used for the predictor. 
            // The solution is left untouched. 
            if (integCoeffs.method()==IntegratorCoeffs::Method::AdamsMoulton && integCoeffs.order()==2) {
                // Need at least 3 past points
                if (trapHistory>=3) {
                    // Vectors
                    auto& solutionVector1 = solution.vector(1);
                    auto& solutionVector2 = solution.vector(2);
                    auto& solutionVector3 = solution.vector(3);
                    
                    // Past timesteps
                    auto hk1 = pastTimesteps.at(0);
                    auto hk2 = pastTimesteps.at(1);
                    
                    // 
                    filteredSolutionVector[0] = 0;
                    for(UnknownIndex i=1; i<=n; i++) {
                        // Latest point
                        auto x0 = solution.vector()[i];
                        // Past points
                        auto x1 = solutionVector1[i];
                        auto x2 = solutionVector2[i];
                        auto x3 = solutionVector3[i];
                        
                        // We take 4 consecutive points, 3 from history (x1, x2, x3-oldest) 
                        // and the current solution (x0). 
                        // We form two linear envelopes:
                        // - first from points x1 and x3 (k13)
                        // - second from points x0 and x2 (k02)
                        // Slope of envelope defined by x1 and x3
                        auto k13 = (x1-x3)/(hk1+hk2);
                        // Slope of envelope defined by x2 and x0
                        auto k02 = (x0-x2)/(hk1+hk);

                        // This code computes the crossing of two envelopes and sets the correction triggering flag
                        // The idea is: if crossing is between points x3 and x0, do no correction. 
                        // Force correction if the two envelopes are parallel. 
                        // Find crossing, decide if we do correction. 
                        // Disabled for now. 
                        bool correct = false;
                        // auto kdelta = k13-k02;
                        // if (kdelta==0) {
                        //     // Lower and upper envelope are parallel, correct
                        //     correct = true;
                        // } else {
                        //     // Compute crossing
                        //     auto hcross = (x2+k02*hk1-x1)/kdelta;
                        //     // Crossing after x0 or before x3
                        //     if (hcross>hk || hcross<-(hk1+hk2)) {
                        //         correct = true;
                        //     }
                        // }

                        // Always correct, this flag is kept so that we can later enable the above code
                        // for crossing detection. 
                        correct = true;
                        if (correct) {
                            // Do correction
                            auto deltaEnvelopeAt2 = x2 - (x3+k13*hk2);
                            // Corrected x0 with half of envelope width
                            filteredSolutionVector[i] = x0 - deltaEnvelopeAt2/2;
                        } else {
                            // No correction
                            filteredSolutionVector[i] = x0;
                        }
                    }
                } else {
                    // Not enough points yet, copy point
                    filteredSolutionVector = solutionVector;    
                }
                // Increase timepoint counter
                if (trapHistory<10) {
                    trapHistory++;
                }
            } else {
                // Not trapezoidal algorithm, copy point
                filteredSolutionVector = solutionVector;
                // reset timepoint counter
                trapHistory = 0;
            }
        }

        // Handle Finish and Stop
        if (nrSolver.checkFlags(TranNRSolver::Flags::Finish)) {
            if (debug>1) {
                Simulator::dbg() << "Finish requested during transient analysis.\n";
            }
        }
        if (nrSolver.checkFlags(TranNRSolver::Flags::Stop)) {
            if (debug>1) {
                Simulator::dbg() << "Stop requested during transient analysis.\n";
            }
        }

        // Next break point assuming tSolve will be accepted,
        nextBreakPoint = nrSolver.evalSetup().data.nextBreakPoint;
        auto boundStep = nrSolver.evalSetup().data.boundStep;
        auto discontinuity = nrSolver.evalSetup().data.discontinuity;
        // Update breakpoint with stop and start time, ignore breakpoints <= tSolve
        // tsolve=tk+hk>0 because tk>=0 and hk>0. 
        updateBreakPoint(nextBreakPoint, params.stop, tSolve);
        updateBreakPoint(nextBreakPoint, params.start, tSolve);

        // Inject noise breakpoint
        if (params.noisefmax && params.noisebreak) {
            // Use white block to determine breakpoint, as good as any other
            auto tNextBr = whiteBlock->nextBreakpoint(tSolve);
            // SDE returns 0 (no breakpoint)
            if (tNextBr) {
                updateBreakPoint(nextBreakPoint, tNextBr, tSolve);
            }
        }

        // Maximal timestep 
        double hmax;
        hmax = params.stop - params.start;
        // Limit to tran_rmax*step if tran_rmax>=1
        if (options.tran_rmax>=1 && params.step>0) {
            hmax = std::min(hmax, options.tran_rmax*params.step);
        } 
        // Limit to (stop-start)/tran_minpts if tran_minpts>0
        if (options.tran_minpts>0) {
            // distance to stop
            hmax = std::min(hmax, (params.stop - params.start)/options.tran_minpts); // - tSolve;
        }
        // Limit by maxstep if given
        if (params.maxstep>0) {
            hmax = std::min(hmax, params.maxstep);
        }
        // Limited by transient noise sampling time
        if (noiseStepLimit>0) {
            hmax = std::min(hmax, noiseStepLimit);
        }
        // Limit by maxFreq (tran_ffmax*period/2)
        // Maybe get rid of this
        // Use esInit's computed maxFreq value
        if (options.tran_ffmax>0 && esInit.data.maxFreq>0) { 
            hmax = std::min(hmax, options.tran_ffmax/(2*esInit.data.maxFreq));
        }

        // Assume strong SDE convergence
        auto strongConv = true;

        bool accept;
        double hkNew;
        // Can we compute LTE?
        // - need enough points in history
        // - if we have discontinuity it must be in derivatives above order+1
        auto computeLte = (
            pointsSinceLastDiscontinuity>=predictorCoeffs.minimalPredictorHistory() &&
            (discontinuity<0 || discontinuity>order+1)
        );

        // Upper limit for extending the timestep to reach a close break point
        // LTE timestep limit if available, otherwise hkNew (no extension)
        double hkUpper;
        Int newOrder = order;
        if (!solutionOk) {
            // Solver failed
            accept = false;
            // New timestep will be shorter
            hkNew = hk*options.tran_ft;
            hkUpper = hkNew;
            // Reduce integration order to 1
            newOrder = 1;
            if (debug>0) {
                Simulator::out() << errors.format() << "\n";
                Simulator::dbg() << "  Solver failed, will reject point.\n";
            }
        } else if (!computeLte) {
            // Cannot use LTE timestep control, not even with order=1, 
            // because there are not enough points in the history for predictor. 
            // Accept timestep, use the same timestep again. 
            accept = true;
            hkNew = hk;
            hkUpper = hkNew;
            if (debug>1) {
                Simulator::dbg() << "  Cannot estimate LTE. Will accept the point and keep the step unchanged.\n";
            }
        } else {
            // Solution OK, solver iterations count small enough, assume the timestep will be accepted
            // We have a predicted value because havePredicotr==false was handled in previous else if. 
            accept = true;
            // Compute (corrector - predictor) and scale to obtain LTE
            // factor is always<1 because errorCoeff() of polynomial predictor is negative while 
            // the errorCoeff() of integrator is positive
            double factor = integCoeffs.errorCoeff() / (integCoeffs.errorCoeff()-predictorCoeffs.errorCoeff());
            // Assume 2*hk as new timestep
            hkNew = 2*hk;
            // No LTE limit if LTE is 0
            hkUpper = std::numeric_limits<double>::infinity();

            // Spectre reference value for reltol
            // (from Designer's guide to Spice and Spectre)
            // global      .. max abs over time and nodes 
            // local       .. max abs over time, individual for each node 
            // pointlocal  .. abs, individual for each node 
            //
            // pointglobal .. max abs over nodes, individual for each time (an extra not availbale in Spectre)
            //
            // relref       solution delta      lte criterion   residual criterion      errpreset (Spectre)
            //              (2.9)               (4.57)          (2.10)
            // allglobal    global              global          global                  liberal
            // sigglobal    global              global          local                   moderate
            // alllocal     local               local           local                   conservative
            // pointlocal   pointlocal          pointlocal      pointlocal

            // Go through all unknowns, except for the ground
            bool haveRatio = false;
            double maxRatio = 0.0;

            // LTE is computed based on filtered solution if tran_trapltefilter is enabled. 
            // Unfiltered solution is the noiseless solution in transient noise analysis 
            // and plain solution in ordinary transient analysis. 
            auto& unfilteredSolution = (computeNoiseContribution) ? noiselessSolution : solution.vector();
            for(decltype(n) i=1; i<=n; i++) {
                // Skip algebraic unknowns (not in reactive residual), they may legally jump
                if (!circuit.unknownInReactiveResidual(i)) {
                    continue;
                }

                // Get unknown nature index
                auto ndx = commons.unknown_natureIndex[i];

                double lte;
                if (
                    options.tran_trapltefilter && 
                    integCoeffs.method()==IntegratorCoeffs::Method::AdamsMoulton && 
                    integCoeffs.order()==2
                ) {
                    // Use filtered history if the algorithm we are using is trapezoidal
                    // and tran_trapltefilter is enabled. 
                    lte = factor*(filteredSolution.vector()[i] - predictedSolution[i]);
                } else {
                    lte = factor*(unfilteredSolution[i] - predictedSolution[i]);
                }
                
                // Compute tolerance
                // Scale tolerance by lteratio>1
                // Greater lteratio results in greater LTE tolerance and greater timestep

                double tolref = 0;
                if (options.relreflte == SimulatorOptions::relrefGlobal) {
                    // Maximum over all unknowns, maximum over past timepoints
                    tolref = nrSolver.globalMaxSolution()[ndx];
                } else if (options.relreflte == SimulatorOptions::relrefPointGlobal) {
                    // Maximum over all unknowns, for each timepoint
                    tolref = nrSolver.pointMaxSolution()[ndx];
                } else if (options.relreflte == SimulatorOptions::relrefLocal) {
                    // For each unknown, maximum over past timepoints
                    tolref = nrSolver.historicMaxSolution()[i];
                } else if (options.relreflte == SimulatorOptions::relrefPointLocal) {
                    // For each unknown, for each timepoint
                    tolref = solution.vector()[i];
                } else if (options.relreflte == SimulatorOptions::relrefRelref) {
                    if (options.relref == SimulatorOptions::relrefAlllocal) {
                        // For each unknown, maximum over past timepoints
                        tolref = nrSolver.historicMaxSolution()[i];
                    } else if (options.relref == SimulatorOptions::relrefSigglobal) {
                        // Maximum over all unknowns, maximum over past timepoints
                        tolref = nrSolver.globalMaxSolution()[ndx];
                    } else if (options.relref == SimulatorOptions::relrefAllglobal) {
                        // Maximum over all unknowns, maximum over past timepoints
                        tolref = nrSolver.globalMaxSolution()[ndx];
                    } else {
                        errors.push(TranBadLteReference{});
                        co_yield CoreState::Aborted;
                        co_return;
                    }
                } else {
                    errors.push(TranBadLteReference{});
                    co_yield CoreState::Aborted;
                    co_return;
                }
                double tol = std::max(std::fabs(tolref*options.reltol), commons.unknown_abstol[i]);

                // When performing transient noise, tol should never be below noise contribution
                if (computeNoiseContribution) {
                    tol = std::max(tol, std::abs(nrSolver.noiseSolutionContribution()[i])*options.tran_noiselte);
                }

                // std::cout << i << " predicted=" << predictedSolution[i] 
                //     << " obtained=" << solution.vector()[i]
                //     << " delta=" << (solution.vector()[i] - predictedSolution[i])
                //     << " lte=" << lte << " tol=" << tol << "\n";// ratio>1 means we need to decrease timestep
                
                double ratio;
                if (options.tran_spicelte) {
                    // SPICE forgets to divide tol by (order+1)!
                    ratio = std::abs(lte)/(tol*options.tran_lteratio*IntegratorCoeffs::ffactorial(order+1));
                } else {
                    ratio = std::abs(lte)/(tol*options.tran_lteratio);
                }
                // Looking for largest ratio (worst LTE)
                if (ratio>maxRatio) {
                    maxRatio = ratio;
                }

            }
            // Update timestep only if maxRatio>0 (0 means no LTE, so step can become infinite)
            // LTE grows with (order+1)-th power of the timestep
            if (maxRatio>0) {
                double hkFactor;
                if (options.tran_spicelte) {
                    hkFactor = std::pow(maxRatio, -1.0/order);
                } else {
                    hkFactor = std::pow(maxRatio, -1.0/(order+1));
                }
                // auto hkFactor = std::pow(maxRatio, -1.0/(order));
                hkUpper = hk * hkFactor;
                hkNew = std::min(hkNew, hkUpper);
            }
            if (debug>1) {
                ss.str(""); ss << maxRatio;
                Simulator::dbg() << "  Maximal LTE/tol="+ss.str();
                ss.str(""); ss << hkNew;
                Simulator::dbg() << " suggests dt="+ss.str();
                Simulator::dbg() << ".\n";
            }
            
            // Prevent acceptance if strong convergence failed, halve step
            if (!strongConv) {
                accept = false;
                hkNew = std::min(hkNew, hk/2);
                hkUpper = hkNew;
            }
            
            // hkNew is now the smallest of these two
            // - 2*hk
            // - maximal timestep from t_k to t_{k+1} that keeps LTE small enough
            auto hkRatio = hk/hkNew;
            if (options.tran_redofactor>0 && hkRatio > options.tran_redofactor) {
                // The timestep we used for reaching t_{k+1} is greater than tran_redofactor*hkNew. 
                // LTE is too large, need to reject timepoint
                accept = false;
                if (debug>0) {
                    ss.str(""); ss << hkNew;
                    Simulator::dbg() << "  Timestep too large, hk/hknew=" << hkRatio << ". Will reject point.\n";
                }
            } else {
                // LTE at t_{k+1} is small enough, accept timestep, 
                // use hkNew as next timestep
                accept = true;
                // Increase order
                if (newOrder<maxOrder) {
                    newOrder = newOrder + 1;
                    if (debug>1) {
                        Simulator::dbg() << "  Increasing order to "+std::to_string(newOrder)+".\n";
                    }
                }
            }
        }

        // If breakpoint reached at accepted point, 
        // check if we have at least 3 points since last discontinuity. 
        // The current point does not count yet. 
        // Note that this is no way to compare floats, 
        // but we set tSolve to breakPoints.at(0) when we 
        // reached breakPoints.at(0) so it should be OK. 
        if (accept && tSolve == breakPoints.at(0) && pointsSinceLastDiscontinuity<2) {
            // Halve the step to produce one extra point, reject
            accept = false;
            hkNew = hkNew/2;
            if (debug>1) {
                Simulator::dbg() << "  Breakpoint too soon after discontinuity, rejecting point.\n";
            }
        }
        
        // 
        // Beyond this point we are no longer allowed to change accept
        // 

        // Timestep computation and breakpoint handling

        // Origin from which timestep cutting due to break point will take place
        double cutOrigin;
        if (accept) {
            // Accepting the timepoint

            // Update maxima
            nrSolver.updateMaxima();

            circuit.tables().accounting().acctNew.accepted++;
            
            // Note that this is no way to compare floats, 
            // but we set tSolve to breakPoints.at(0) when we 
            // reached breakPoints.at(0) so it should be OK. 
            if (tSolve == breakPoints.at(0)) {
                // At last stored breakpoint
                // Store next break point
                breakPoints.add(nextBreakPoint);

                // We are at a discontinuity
                discontinuity = 1;
            } else {
                // Last stored break point not reached yet
                // Is next break point after tSolve
                if (nextBreakPoint>tSolve) {
                    // Replace last stored break point
                    breakPoints.at(0) = nextBreakPoint;
                }
            }
            // Update maximal timestep due to break points
            hmax = std::min(hmax, options.tran_fbr*(breakPoints.at(0)-breakPoints.at(1))); 
            
            // Store last accepted boundStep and hmax value
            acceptedBoundStep = boundStep;
            acceptedHmax = hmax;

            // Timestep cutting origin is tSolve
            cutOrigin = tSolve;
        } else {
            // Rejecting the timepoint
            circuit.tables().accounting().acctNew.rejected++;
            // Fallback point tk should be between breakPoints.at(1) and breakPoints.at(0)
            // If not, panic
            if (tk<breakPoints.at(1) || tk>breakPoints.at(0)) {
                DBGCHECK(true, "Internal breakpoint handling error at rejection, t="+std::to_string(tk)+".");
                errors.push(TranBreakpointPanic{});
                co_yield CoreState::Aborted;
                co_return;
            }
            // Is next break point after tk
            if (nextBreakPoint>tk) {
                // Replace last stored break point
                breakPoints.at(0) = nextBreakPoint;
            }
            // Update maximal timestep due to break points
            hmax = std::min(acceptedHmax, options.tran_fbr*(breakPoints.at(0)-breakPoints.at(1)));

            // Use boundStep of last accepted point
            boundStep = acceptedBoundStep;
            
            // Timestep cutting origin is tk
            cutOrigin = tk;
        }

        // Limit timestep due to requests from instances
        // Prevent step bounding if it means a very small step
        if (boundStep>0 && boundStep>options.tran_bstimetol*timeRelativeTolerance*tSolve) {
            if (debug>1 && boundStep<hkNew) {
                ss.str(""); ss << boundStep;
                Simulator::dbg() << "  Instance(s) limit timestep to dt="+ss.str()+".\n";
            }
            hkNew = std::min(hkNew, boundStep);
            hkUpper = std::min(hkUpper, boundStep);
        }

        // Limit timestep due to hmax
        if (hmax>0) {
            if (hmax<hkNew && debug>1) {
                ss.str(""); ss << hmax;
                Simulator::dbg() << "  Timestep limited by hmax to dt="+ss.str()+".\n";
            }
            hkNew = std::min(hkNew, hmax);
            hkUpper = std::min(hkUpper, hmax);
        }

        // Timepoint (break point) to which hkNew should be cut
        double cutPoint = breakPoints.at(0);
        if (debug>1) {
            ss.str(""); ss << cutPoint;
            Simulator::dbg() << "  Next break point is at t="+ss.str()+".\n";
        }

        // Timestep cutting (next point crosses breakpoint)
        // and shortening (next point close to, but before breakpoint)
        double tSolveNew;
        std::tie(hkNew, tSolveNew) = cutTimestep(cutOrigin, cutPoint, hkNew, hkUpper, debug);
        
        // // Force timepoints
        // if (nPoints+1<nGlobalDbg) {
        //     hkNew=globalDbg[nPoints+1][0]-tSolve;
        //     accept=true;
        // }
        // 
        // // Check point 
        // auto sol = solution.vector()[1];
        // auto refSol = globalDbg[nPoints][1];
        // if (std::abs(sol-refSol)>1e-4) {
        //     int a=1;
        // }
        
        // Accept or reject
        if (accept) {
            nPoints++; 
            
            // If we are accepting a point at a discontinuty
            // TODO: make this smarter. No need to reset always. 
            // Sometimes can just make sure newOrder<=discontinuity-2. 
            // Need discontinuity history to find out how many usable points we have
            // for given integration order. 
            if (discontinuity>=0) {
                if (debug>1) {
                    ss.str(""); ss << tSolve;
                    Simulator::dbg() << "  Discontinuity reached at t=" << ss.str() << ", setting order to 1.\n";
                }
                
                // Set order to 1
                newOrder = 1;

                // Reset points since last discontinuity counter
                pointsSinceLastDiscontinuity = 1;
            } else {
                // Not at a discontinuity, increase counter
                pointsSinceLastDiscontinuity++;
            }
            
            if (debug>0) {
                ss.str(""); ss << tSolve;
                Simulator::dbg() << "Point #"+std::to_string(nPoints)+" about to be accepted at t="+ss.str() << ", dt=";
                ss.str(""); ss << hkNew;
                Simulator::dbg() << ss.str();
                Simulator::dbg() << ", order=" << newOrder << ".\n";
            }
            
            // Handle delay lines
            if (circuit.delayHistoryCount()>0) {
                // Add new sample to delay
                delayLines_.addSample(solution.vector(), tSolve, timepointHistory_);
            }
            
            setProgress(tSolve, tSolve);

            // Check if we are done
            if (
                tSolve-params.stop>=-timeRelativeTolerance*params.stop ||
                nrSolver.evalSetup().data.requests.finish
            ) {
                // Perform final step
                if (!finalStepOk(tSolve, hk, nrSolver.evalSetup().data.requests.finish)) {
                    co_yield CoreState::Aborted;
                    co_return;
                }
                finished = true;
            }

            // Accept point in devices
            if (!circuit.accept(tSolve, hk)) {
                co_yield CoreState::Aborted;
                co_return;
            }

            // Notify subclasses (e.g. PssTranCore) of the accepted point.
            // Pass 'order' (the order used by integCoeffs at this step), not
            // 'newOrder' (the order chosen for the next step).  The PSS
            // sensitivity integrator must replay integCoeffs with the same
            // order that was in effect when this step was accepted.
            // This is a customization function.
            // A subclass reports its own failure by pushing onto errors.
            // Called before pastTimesteps/tk are updated below, so a
            // subclass reading getIntegCoeffs()/getPastTimesteps() here sees
            // exactly the state compute() used for this step - not a buffer
            // that has already been advanced past it.
            auto [onTsAcceptOk, onTsAcceptStepBound] = postAccept(tSolve, hk, order, errors);
            if (!onTsAcceptOk) {
                co_yield CoreState::Aborted;
                co_return;
            }
            // Step bounding requested by postAccept()
            // Prevent step bounding if it means a very small step
            if (onTsAcceptStepBound>0 && onTsAcceptStepBound>options.tran_bstimetol*timeRelativeTolerance*tSolve) {
                if (onTsAcceptStepBound<hkNew) {
                    if (debug>1) {
                        Simulator::dbg() << "  onTimeStepAccept() reduced step to " << onTsAcceptStepBound << ".\n";
                    }
                    hkNew = onTsAcceptStepBound;
                    tSolveNew = tSolve + hkNew;
                }
            }
            
            // Write results, starting at tSolve=params.start
            if (tSolve>=params.start-timeRelativeTolerance*tk) {
                if (params.write && !Simulator::noOutput() && outfile) {
                    if (!outfile->addPoint(errors)) {
                        co_yield CoreState::Aborted;
                        co_return;
                    }
                }
            }

            // Store timestep
            pastTimesteps.add(hk);

            // Advance time
            tk = tSolve;

            // Verilog-AMS LRM states that Finish and Stop should be taken into account
            // at converged iterations (we assume that this means accepted timepoints in transient analysis). 
            
            // Handle stop
            if (nrSolver.evalSetup().data.requests.stop) {
                if (debug) {
                    Simulator::dbg() << "Stopping analysis on request.\n";
                }
                co_yield CoreState::Stopped;
            }

            // Exit
            if (finished) {
                // Handle finish
                if (nrSolver.evalSetup().data.requests.finish) {
                    if (debug) {
                        Simulator::dbg() << "Ending analysis on request.\n";
                    }
                    co_yield CoreState::Finished;
                    co_return;
                }
                break;
            }

            // Advance transient noise generators
            if (noisefmax) {
                auto [ok, changed] = nrSolver.advanceNoise(tSolveNew, hkNew, randomGenerator, errors);
                if (!ok) {
                    co_yield CoreState::Aborted;
                    co_return;
                }
            }

            // Advance history so that t_{k+1} (slot 0) becomes t_k (slot 1)
            solution.advance();
            states.advance();
            if (options.tran_trapltefilter) {
                filteredSolution.advance();
            }
        } else {
            if (debug>0) {
                ss.str(""); ss << tSolve;
                Simulator::dbg() << "Point rejected at t="+ss.str()+", dt=";
                ss.str(""); ss << hkNew;
                Simulator::dbg() << ss.str();
                Simulator::dbg() << ", order=" << newOrder << ".\n";
            }
            
            // Nothing to do, t_k slot (1) remains at the same place

            // Revert transient noise generators
            if (noisefmax) {
                // time difference instead of h is wrong
                nrSolver.revertNoise(tSolveNew, hkNew, randomGenerator);
            }
        }

        // Set new hk, tSolve, and order
        hk = hkNew;
        tSolve = tSolveNew;
        order = newOrder;
        
        // Check for timestep too small
        if (hk<tSolve*timeRelativeTolerance) {
            errors.push(TranTimestepTooSmall{});
            co_yield CoreState::Aborted;
            co_return;
        }

        // If we just accepted a timepoint, we still have points to compute, and tran_contbypass=1
        // request full bypass in next NR iteration because 
        // all instance cores are already evaluated at the inputs corresponding to the last NR iteration. 
        if (accept && options.nr_contbypass) {
            commons.requestForcedBypass = true; 
        }
    } // while

    if (debug) {
        if (finished) {
            Simulator::dbg() << "Transient analysis finished.\n";
        }
    }
}

std::tuple<double, double> TranCore::cutTimestep(double cutOrigin, double cutPoint, double hk, double hkUpper, Int debug) {
    std::stringstream ss;
    auto tNext = cutOrigin + hk;
    if (tNext>cutPoint) {
        // Next point crosses the cut point, cut the next step
        // Make sure next solve point is exactly at breakpoint
        hk = cutPoint - cutOrigin;
        if (debug>1) {
            ss.str(""); ss << hk;
            Simulator::dbg() << "  Timestep cut due to break point, dt="+ss.str()+".\n";
        }
        return std::make_tuple(hk, cutPoint);
    } else if (cutPoint-tNext<0.1*hk && cutPoint-cutOrigin<=hkUpper) {
        // Next point is close to the cut point, extending the timestep
        // to reach the cut point does not exceed the upper limit
        hk = cutPoint - cutOrigin;
        if (debug>1) {
            ss.str(""); ss << hk;
            Simulator::dbg() << "  Next timepoint is close to a break point. Extending timestep to dt="+ss.str()+".\n";
        }
        return std::make_tuple(hk, cutPoint);
    } else if (cutPoint-tNext<0.1*hk) {
        // Cut point is not crossed, but next point is close to the cut point
        // Shorten timestep, i.e. divide hk by two so that the timestep after hk will not be too small
        hk /= 2;
        if (debug>1) {
            ss.str(""); ss << hk;
            Simulator::dbg() << "  Next timepoint is close to a break point. Setting dt="+ss.str()+".\n";
        }
        return std::make_tuple(hk, cutOrigin + hk);
    } else {
        // No cutting or shortening
        return std::make_tuple(hk, tNext);
    }
}

std::tuple<bool, bool> TranCore::finalEvaluation(double t, double dt, ErrorConsumer& errors) {
    // Copy of solver's evaluator setup, evaluate only (no Jacobian, no RHS, nothing loaded,
    // no state stored, no integration)
    auto es = nrSolver.evalSetup();
    es.time = t;
    es.dt = dt;
    es.initialStep = false;
    es.finalStep = true;
    es.nodesetEnabled = false;
    es.icEnabled = false;
    es.enableLimiting = false;
    es.initializeLimiting = false;
    es.allowBypass = false;
    es.forceBypass = false;
    es.requestHighPrecision = true;
    es.evaluateResistiveJacobian = false;
    es.evaluateReactiveJacobian = false;
    es.evaluateLinearizedResistiveRhsResidual = false;
    es.evaluateLinearizedReactiveRhsResidual = false;
    es.evaluateNoise = false;
    es.storeReactiveState = false;
    es.integCoeffs = nullptr;
    es.computeBoundStep = false;
    es.computeNextBreakpoint = false;
    es.computeMaxFreq = false;
    es.checkReactiveConvergece = false;
    if (!circuit.evalAndLoad(commons, &es, nullptr, nullptr, errors)) {
        errors.push(TranFinalEvaluationFailed{});
        return std::make_tuple(false, false);
    }
    return std::make_tuple(true, es.data.requests.abort);
}

// Runs analysis to the end, ignores Stopped, does not return information on 
// whether Finished/Stopped was encountered
bool TranCore::run(bool continuePrevious, ErrorConsumer& errors) {
    auto c = coroutine(continuePrevious, errors);
    bool ok = true;
    while (!c.done()) {
        auto state = c.resume();
        if (state==CoreState::Aborted) {
            ok = false;
            break;
        }
        if (state==CoreState::Finished) {
            break;
        }
        // Do not exit on Stopped
    }
    return ok;
}

void TranCore::dump(std::ostream& os) const {
    AnalysisCore::dump(os);
    os << "  Points accepted: "+std::to_string(nPoints)+"\n";
    os << "  Last accepted point at: "+std::to_string(tk)+"\n"; 
}

}
