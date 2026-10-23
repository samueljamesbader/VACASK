#include <vector>
#include <algorithm>
#include <numbers>
#include "core.h"
#include "corehb.h"
#include "hmtpsrc.h"
#include "simulator.h"
#include "common.h"

namespace NAMESPACE {

Id HBCore::solutionTag = Id::createStatic("hb");

Id HBCore::truncateBox = Id::createStatic("box");
Id HBCore::truncateDiamond = Id::createStatic("diamond");
Id HBCore::truncateHybrid = Id::createStatic("hybrid");

Id HBCore::sampleUniform = Id::createStatic("uniform");
Id HBCore::sampleRandom = Id::createStatic("random");
Id HBCore::sampleMixed = Id::createStatic("mixed");

HBParameters::HBParameters() {
    truncate = HBCore::truncateHybrid;
    sample = HBCore::sampleUniform;
}

template<> int Introspection<HBParameters>::setup() {
    registerMember(freq);
    registerMember(nharm);
    registerMember(immax);
    registerMember(truncate);
    registerMember(samplefac);
    registerMember(tstart);
    registerMember(nper);
    registerMember(sample);
    registerMember(shift);
    registerMember(write);
    registerMember(nodeset);
    registerMember(store);
    registerMember(solver);

    return 0;
}
instantiateIntrospection(HBParameters);

HBCore::HBCore(
    OutputDescriptorResolver& parentResolver, HBParameters& params, Circuit& circuit, CommonData& commons,
    CSCBlockSparseRealMatrix& jacColoc, CSCBlockSparseRealMatrix& jacobian, VectorRepository<double>& solution, 
    DelayLines& delayLines, DelayMatrixBindings<DenseMatrixView<double>>& delayBindings
) : AnalysisCore(parentResolver, circuit, commons),
    homotopySteps(0),
    jacColoc(jacColoc),
    bsjac(jacobian),
    solution(solution),
    delayLines_(delayLines), 
    delayBindings_(delayBindings), 
    continueState(nullptr),
    outfile(nullptr),
    converged_(false),
    params(params),
    hbResolver_(circuit),
    nrSolver(circuit, commons, jacColoc, jacobian, solution, solutionFD,
             timepoints, spurs_,
             APFT, IAPFT, OmegaGamma, GammaInvColumnMajor,
             delayLines_, delayBindings_,
             nrSettings) {
};

HBCore::~HBCore() {
    outfile.reset();
}

bool HBCore::addCoreOutputDescriptors(ErrorConsumer& errors) {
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

bool HBCore::addDefaultOutputDescriptors(ErrorConsumer& errors) {
    // If output is suppressed, skip all this work
    if (!params.write || Simulator::noOutput()) {
        return true;
    }
    if (savesCount==0) {
        return addAllUnknowns(PTSave("default", Id(), Id()), errors);
    }
    return true;
}

bool HBCore::resolveOutputDescriptors(bool strict, ErrorConsumer& errors) {
    // Clear output sources
    outputSources.clear();
    // Resolve output descriptors
    bool ok = true;
    for (auto it = outputDescriptors.cbegin(); it != outputDescriptors.cend(); ++it) {
        Node *node;
        Instance *inst;
        // TODO: handle output variables someday
        switch (it->type) {
        case OutdSolComponent:
            ok = addComplexVarOutputSource(strict, it->id, outputPhasors, 1, 0, it->name, errors); 
            break;
        case OutdFrequency:
            outputSources.emplace_back(&outputFreq, it->name);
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

bool HBCore::initializeOutputs(const std::string& name, ErrorConsumer& errors) {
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
        outfile->setPlotname("Harmonic Balance Analysis");
    }
    if (!outfile->prologue(errors)) {
        return false;
    }

    return true;
}

bool HBCore::finalizeOutputs(ErrorConsumer& errors) {
    bool ok = true;
    if (outfile) {
        ok = outfile->epilogue(errors);
        outfile.reset();
    }

    // Write solution to repository if analysis is OK
    if (converged_ && params.store.length()>0) {
        auto& sol = circuit.newStoredSolution(params.store);
        sol.setTypeTag(solutionTag);
        sol.setNames(circuit);
        sol.setCxValues(solutionFD);
        sol.setSpurs(spurs_);
        sol.setAuxRealVector(timepoints);
    }
    return ok;
}

bool HBCore::deleteOutputs(Id name, ErrorConsumer& errors) {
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

bool HBCore::storeState(size_t ndx, bool storeDetails) {
    auto& repo = coreStates.at(ndx);
    repo.solution.setTypeTag(solutionTag);

    // Store current solution as annotated solution
    if (storeDetails) {
        repo.solution.setNames(circuit);
    } else {
        repo.solution.clearNames();
    }
    
    // Store solution in frequency domain (complex spectrum)
    repo.solution.setCxValues(solutionFD);
    
    // Store frequencies
    repo.solution.setSpurs(spurs_);
    repo.solution.setAuxRealVector(timepoints);
    
    // Stored state is coherent and valid
    repo.coherent = true;
    repo.valid = true;
    return true;
}

bool HBCore::restoreState(size_t ndx) {
    auto& state = coreStates.at(ndx);
    if (state.valid) {
        // State is valid
        continueState = &state;
        return true;
    } else { 
        // Nothing to restore, do not use continuation mode
        return false;
    }
}

bool HBCore::buildGrid(ErrorConsumer& errors) {
    auto n = params.freq.size();

    auto& options = circuit.simulatorOptions().core();
    auto debug = options.hb_debug>2;
    
    if (params.freq.size()<1) {
        errors.push(HbFreqEmpty{});
        return false;
    }
    
    // Check freq
    for(decltype(n) i=0; i<n; i++) {
        if (params.freq[i]==0.0) {
            errors.push(HbFreqZeroExplicit{});
            return false;
        }
    }

    // Harmonics count
    std::vector<Int> nHarmonics;

    // If nharm is a scalar, construct a vector
    if (params.nharm.type()==ValueType::Int) {
        auto nScalar = params.nharm.val<Int>();
        if (nScalar<=0) {
            errors.push(HbNharmNonPositive{});
            return false;
        }
        nHarmonics.resize(n, nScalar);
    } else if (params.nharm.type()==ValueType::IntVec) {
        auto& nVector = params.nharm.val<IntVector>();
        for(auto nh : nVector) {
            if (nh<=0) {
                errors.push(HbNharmComponentNonPositive{});
                return false;
            }
        }
        auto nharmCount = nVector.size();
        if (nharmCount!=n) {
            errors.push(HbNharmCountMismatch{});
            return false;
        }
        nHarmonics = nVector;
    } else {
        errors.push(HbNharmType{});
        return false;
    }

    if (!(
        params.truncate==HBCore::truncateBox || 
        params.truncate==HBCore::truncateDiamond ||
        params.truncate==HBCore::truncateHybrid
    )) {
        errors.push(HbTruncateUnknown{});
        return false;
    }

    if (!spurs_.build(params.freq, nHarmonics, params.immax, params.truncate==HBCore::truncateHybrid, debug)) {
        errors.push(HbSpursBuildFailed{});
        return false;
    }

    if (spurs_.spectrum().size()<2) {
        errors.push(HbSpectrumTooSmall{});
        return false;
    }

    return true;
}

bool HBCore::writeOutputPoints(ErrorConsumer& errors) {
    auto n = circuit.unknownCount();
    auto nf = spurs_.spectrum().size();

    // Collect results for one frequency, need a slot for ground
    outputPhasors.upsize(1, n+1);
    auto outvec = outputPhasors.data();
    // Set ground unknown to zero
    outvec[0] = 0.0;
    // Go through frequencies
    VectorView outvecView(outvec, 1, n, 1);
    for(decltype(nf) k=0; k<nf; k++) {
        outputFreq = spurs_.spectrum()[k];
        // Fill outvec entries with column k of solutionFD (n x nf, row-major)
        VectorView solutionFDColView(solutionFD.data(), k, n, nf);
        outvecView = solutionFDColView;
        // Dump values at current frequency to output
        if (!outfile->addPoint(errors)) {
            return false;
        }
    }
    return true;
}

// Called after build
bool HBCore::evaluate(bool atNodeset, bool noiseModulation, ErrorConsumer& errors) {

    // Unlock delays, allow delay change
    delayLines_.clearChanged();
    delayLines_.lock(false);

    auto& options = circuit.simulatorOptions().core();
    nrSettings = NRSettings {
        .debug = options.nr_debug, 
        .matrixCheck = bool(options.matrixcheck), 
    };

    // Get sizes
    auto n = circuit.unknownCount();
    auto nt = timepoints.size();
    
    // Do we need the values of the time-domain noise modulation functions
    if (noiseModulation) {
        // Scale vector
        noiseModulationTd.resize(nt*circuit.noiseModulationSlotsCount());
        // Install in evaluator
        auto& ls = nrSolver.loadSetup();
        ls.noiseModulationFunction = &noiseModulationTd;
        ls.noiseSourceStride = nt;
        noiseExponent.resize(circuit.noiseModulationSlotsCount());
        ls.noiseExponent = &noiseExponent;
        // Ask OSDI models to compute their noise-related state (e.g. the
        // operating-point-dependent current squared that scales flicker
        // noise) so load_noise_params() below has something to read.
        nrSolver.evalSetup().evaluateNoise = true;
    }

    bool nodesetOk = true;

    // if evaluating at nodeset, copy nodeset to solution. 
    if (atNodeset) {
        // Unknowns missing from the stored solution (DC entry not forced) are an error with strictforce, otherwise a warning
        auto& forced = nrSolver.forces(1).unknownForced_;
        for(decltype(n) u=1; u<=n; u++) {
            if (!forced[u*nt]) {
                HbNodesetIncomplete err{circuit.reprNode(u)->name()};
                if (options.strictforce) {
                    errors.push(std::move(err));
                    nodesetOk = false;
                } else {
                    Simulator::wrn() << "Warning, " << err.format() << "\n";
                }
                break;
            }
        }
        // Copy from forces slot 1 to solution vector.
        // solution and the slot-1 force vector both carry an nt-wide bucket.
        solution.upsize(2, (n+1)*nt);
        solution.vector() = nrSolver.forces(1).unknownValue_;
    }
    // Disable forces
    nrSolver.enableForces(0, false);
    nrSolver.enableForces(1, false);
    
    bool isOk = true;

    if (!nodesetOk) {
        isOk = false;
    }
    
    // Rebuild NR solver structures
    if (isOk && !nrSolver.rebuild(n*nt, errors)) {
        errors.push(HbSolverBuildFailed{});
        isOk = false;
    }

    // Initialize NR solver (continue previous)
    if (isOk && !nrSolver.initialize(true, errors)) {
        errors.push(HbSolverInitFailed{});
        isOk = false;
    }

    // Run evaluation (continue previous)
    if (isOk && !nrSolver.evaluate(true, errors)) {
        errors.push(HbEvaluationFailed{});
        isOk = false;
    }

    // Evaluating instead of solving, write results at the stored solution
    if (isOk && atNodeset && outfile && params.write) {
        nrSolver.updateSolutionFD();
        isOk = writeOutputPoints(errors);
    }

    // Remove noise modulation founction pointer from load setup
    if (noiseModulation) {
        auto& ls = nrSolver.loadSetup();
        ls.noiseModulationFunction = nullptr;
        ls.noiseSourceStride = 0;
        ls.noiseExponent = nullptr;
        nrSolver.evalSetup().evaluateNoise = false;
    }

    return isOk;
}

bool HBCore::getFrequencyDomainJacobians(CSCBlockSparseComplexMatrix& jacSpec, const Spurs& prunedSpurs, Vector<Complex>* noiseModulationSpec) {
    // Assumes evaluation was performed, writes frequency domin jacobians to jacSpec
    auto nt = timepoints.size();
    auto nf = spurs_.smsigFreq().size();
    auto dcIndex = spurs_.dcIndex();
    auto nfp = nf-dcIndex; // Number of nonnegative frequencies

    // Pruned spurs
    auto& fullSmsigFreqIndex = prunedSpurs.fullSmsigFreqIndex();
    auto prunedDcIndex = prunedSpurs.dcIndex();
    auto nPrunedFullSpec = fullSmsigFreqIndex.size();

    // Scratchpad for frequency domain spectrum
    Vector<Complex> GFullJac(nfp);
    Vector<Complex> CFullJac(nfp);
    
    // Go through all dense blocks
    auto& positions = circuit.sparsityMap().positions();
    for (MatrixEntryIndex nzIndex = 0; nzIndex < positions.size(); nzIndex++) {
        auto& [pos, flags] = positions[nzIndex];
        // Delay only blocks are skipped, we handle only nonlinear resistive/reactive Jacobian blocks
        if ((flags & EntryFlags::EntryType) == EntryFlags::Delay) {
            continue;
        }

        // Get block position (for debugging), make position 0-based
        auto [i, j] = pos;
        i--;
        j--;

        // Get dense block with Jacobian values at colocation points
        auto [colocBlock, colocPos, colocFlags] = jacColoc.blockFromIndex(nzIndex);
        auto gCol = colocBlock.column(0);
        auto cCol = colocBlock.column(1);

        // Dump collocation points and time-domain Jacobian columns in numpy format
        // {
        //     std::cout << std::scientific << std::setprecision(15);
        //     std::cout << "# Block (" << pos.first << ", " << pos.second << ")\n";
        //     std::cout << "t = np.array([";
        //     for (size_t k = 0; k < nt; k++) {
        //         if (k > 0) std::cout << ", ";
        //         std::cout << timepoints[k];
        //     }
        //     std::cout << "])\n";
        //     std::cout << "gCol = np.array([";
        //     for (size_t k = 0; k < nt; k++) {
        //         if (k > 0) std::cout << ", ";
        //         std::cout << gCol.at(k);
        //     }
        //     std::cout << "])\n";
        //     std::cout << "cCol = np.array([";
        //     for (size_t k = 0; k < nt; k++) {
        //         if (k > 0) std::cout << ", ";
        //         std::cout << cCol.at(k);
        //     }
        //     std::cout << "])\n";
        // }
        
        // APFT on stored time-domain values
        // Start APFT result at imag part of first component
        // First component (DC) is stored in complex vector at dcIndex
        // APFT produces dc, f1real, f1imag, f2real, f2imag, ...
        // but we need   dc, 0, f1real, f1imag, f2real, f2imag, ...
        // We store APFT starting from imaginary part of dc component (after x): 
        //   x, dc, f1real, f1imag, f2real, f2imag, ...
        // them move dc: dc, 0, f1real, f1imag, f2real, f2imag, ...
        // auto gDest = VectorView(reinterpret_cast<double*>(&GCol.at(dcIndex))+1, nt, 1);
        // auto cDest = VectorView(reinterpret_cast<double*>(&CCol.at(dcIndex))+1, nt, 1);
        auto gDest = VectorView(reinterpret_cast<double*>(&GFullJac.at(0))+1, nt, 1);
        auto cDest = VectorView(reinterpret_cast<double*>(&CFullJac.at(0))+1, nt, 1);

        // Transform
        APFT.multiply(gCol, gDest);
        APFT.multiply(cCol, cDest);

        // Move DC from imag to real part, set imag part to 0
        // GCol.at(dcIndex) = GCol.at(dcIndex).imag();
        // CCol.at(dcIndex) = CCol.at(dcIndex).imag();
        GFullJac.at(0) = GFullJac.at(0).imag();
        CFullJac.at(0) = CFullJac.at(0).imag();

        // Divide by 2 all positive frequency components, except DC
        // Spectrum is two-sided, but HB computes a one-sided spectrum
        VectorView gFullJacView(GFullJac, 1, nfp-1, 1);
        VectorView cFullJacView(CFullJac, 1, nfp-1, 1);
        gFullJacView.scale(0.5);
        cFullJacView.scale(0.5);

        // Get FD Jacobian dense block
        auto [fdBlock, fdPos, fdFlags] = jacSpec.blockFromIndex(nzIndex);
        auto GCol = fdBlock.column(0);
        auto CCol = fdBlock.column(1);

        // Copy to frequency domain Jacobian block
        for(decltype(prunedDcIndex) k=0; k<nPrunedFullSpec; k++) {
            auto fullIndex = fullSmsigFreqIndex[k];
            if (fullIndex>=dcIndex) {
                // Positive frequency, GfullJac and CFullJac contain only DC and positive frequencies
                GCol[k] = GFullJac[fullIndex-dcIndex];
                CCol[k] = CFullJac[fullIndex-dcIndex];
            } else {
                // Negative frequency, conjugate corresponding positive frequency
                GCol[k] = std::conj(GFullJac[dcIndex-fullIndex]);
                CCol[k] = std::conj(CFullJac[dcIndex-fullIndex]);
            }
        }
        
        // Conjugates for negative frequencies
        // for(decltype(dcIndex) k=1; k<=dcIndex; k++) {
        //     GCol.at(dcIndex-k) = std::conj(GCol.at(dcIndex+k));
        //     CCol.at(dcIndex-k) = std::conj(CCol.at(dcIndex+k));
        // }
        
        // Dump FD Jacobian columns in numpy format
        // {
        //     auto& freqs = spurs_.smsigFreq();
        //     std::cout << std::scientific << std::setprecision(15);
        //     std::cout << "# Block (" << pos.first << ", " << pos.second << ") FD jacobians\n";
        //     std::cout << "f = np.array([";
        //     for (size_t k = 0; k < nf; k++) {
        //         if (k > 0) std::cout << ", ";
        //         std::cout << freqs[k];
        //     }
        //     std::cout << "])\n";
        //     std::cout << "GCol = np.array([";
        //     for (size_t k = 0; k < nf; k++) {
        //         if (k > 0) std::cout << ", ";
        //         std::cout << GCol.at(k).real() << "+" << GCol.at(k).imag() << "j";
        //     }
        //     std::cout << "])\n";
        //     std::cout << "CCol = np.array([";
        //     for (size_t k = 0; k < nf; k++) {
        //         if (k > 0) std::cout << ", ";
        //         std::cout << CCol.at(k).real() << "+" << CCol.at(k).imag() << "j";
        //     }
        //     std::cout << "])\n";
        // }

    }

    // Do we need noise modulation function spectra
    if (noiseModulationSpec) {
        auto nNoise = circuit.noiseModulationSlotsCount();
        for(decltype(nNoise) i=0; i<nNoise; i++) {
            Vector<Complex> specBlock(nfp);
    
            VectorView tdVec(noiseModulationTd, i*nt, nt, 1);

            // APFT on stored time-domain values, same layout as for Jacobians:
            // write starting at imag part of DC component (see comment above)
            auto specDest = VectorView(reinterpret_cast<double*>(&specBlock.at(0))+1, nt, 1);
            APFT.multiply(tdVec, specDest);

            // Move DC from imag to real part, set imag part to 0
            specBlock.at(0) = specBlock.at(0).imag();

            // Divide by 2 all positive frequency components, except DC
            // Spectrum is two-sided, but HB computes a one-sided spectrum
            VectorView specBlockView(specBlock, 1, nfp-1, 1);
            specBlockView.scale(0.5);

            // Map into slot of noiseModulationSpec holding the two-sided 
            // noise modulation function spectrum. 
            // Slot size is nPrunedFullSpec. 
            VectorView noiseSlot(*noiseModulationSpec, i*nPrunedFullSpec, nPrunedFullSpec, 1);
            for(decltype(prunedDcIndex) k=0; k<nPrunedFullSpec; k++) {
                auto fullIndex = fullSmsigFreqIndex[k];
                if (fullIndex>=dcIndex) {
                    // Positive frequency, specBlock contains only DC and positive frequencies
                    noiseSlot[k] = specBlock[fullIndex-dcIndex];
                } else {
                    // Negative frequency, conjugate corresponding positive frequency
                    noiseSlot[k] = std::conj(specBlock[dcIndex-fullIndex]);
                }
            }
        }
    }

    return true;
}

bool HBCore::rebuild(ErrorConsumer& errors) {

    // Size delay line information
    delayLines_.scale(circuit.delayHistoryCount());
    
    // Check if any device has variable delays, hidden state, or gated global events
    if (circuit.usesIllegalDeviceFeatures(DeviceFlags::VariableAbsdelay | DeviceFlags::HiddenState | DeviceFlags::GatedGlobalEvents, DeviceFlags::None, errors)) {
        errors.push(HbCircuitUsesUnsupportedFeatures{});
        return false;
    }

    // solve=0 ... evaluate, collect spurs and timepoints from stored solution, 
    //             set up solution from stored solution
    //             prepare for linearized circuit evaluation, do not build Jacobian

    // solve=1 ... prepare for solving the HB problem, build Jacobian

    auto& options = circuit.simulatorOptions().core();
    nrSettings = NRSettings {
        .debug = options.nr_debug, 
        .itlim = options.hb_itl, 
        .itlimCont = options.hb_itlcont, 
        .convIter = options.nr_conviter, 
        .residualCheck = bool(options.nr_residualcheck),  
        .dampingFactor = options.nr_damping, 
        .matrixCheck = bool(options.matrixcheck), 
        .rhsCheck = bool(options.rhscheck), 
        .solutionCheck = bool(options.solutioncheck)
    };
    nrSolver.setForcesFactor(0, options.nr_nsforce);
    nrSolver.setForcesFactor(1, options.nr_nsforce);

    // Get nodeset from repository
    AnnotatedSolution* solPtr = nullptr;
    String& solutionName = params.nodeset;
    if (solutionName.length()>0) {
        // Get solution from repository
        solPtr = circuit.storedSolution(solutionName);
    }

    if (params.solve) {
        // Compute set of frequencies
        if (!buildGrid(errors)) {
            return false;
        }

        // Compute colocation
        if (!buildColocation(errors)) {
            return false;
        }

        // Recompute transforms
        if (!buildAPFT(errors)) {
            return false;
        }
    } else {
        // Assume grid, colocation, and APFT are obtained from nodeset
        if (!solPtr || solPtr->typeTag()!=solutionTag) {
            errors.push(HbNodesetNotFound{});
            return false;
        }

        // Copy spurs
        spurs_ = Spurs(solPtr->spurs());

        // Copy colocation
        timepoints = solPtr->auxRealVector();

        // Need APFT for transforming time-domain Jacobian to frequency-domain Jacobian
        if (!buildAPFT(errors)) {
            return false;
        }
    }

    // Number of colocation points
    auto nt = timepoints.size();

    // Timepoint count is now known (both the solve and the nodeset path have
    // populated timepoints); install the resolver on the HB Jacobian so error
    // messages map a block-matrix column index to a circuit node. bsjac only
    // borrows hbResolver_; this core owns it.
    hbResolver_.setTimepointCount(nt);
    bsjac.setResolver(&hbResolver_);

    // Jacobian entries at colocation points, do not create structures for scalar access
    if (!jacColoc.rebuild(circuit.sparsityMap(), circuit.unknownCount(), nt, 2, errors, true)) {
        return false;
    }

    // Build these only if we want to solve the HB problem
    if (params.solve) {
        // HB Jacobian
        if (!bsjac.rebuild(circuit.sparsityMap(), circuit.unknownCount(), nt, nt, errors)) {
            return false;
        }
        // solutionFD - complex vector without bucket
        solutionFD.resize(spurs_.spectrum().size());
    }

    // Bind resistive Jacobian contributions to 0-based subelement (0,0)
    // Bind reactive Jacobian contributions to 0-based subelement (0,1)
    // Bind delay lines to inputs and outputs
    if (!circuit.bind(
        &jacColoc, Component::Real, MatrixEntryPosition(0, 0),
        &jacColoc, Component::Real, MatrixEntryPosition(0, 1),
        &delayLines_,
        errors
    )) {
        errors.push(HbBindFailed{});
        return false;
    }

    // Bind delays to matrix blocks if we are solving the circuit
    if (params.solve) {
        if (!delayLines_.bindToBlockMatrix(bsjac, delayBindings_, errors)) {
            errors.push(HbDelayBindFailed{});
            return false;
        }
    }

    // Prepare nodesets
    auto strictforce = circuit.simulatorOptions().core().strictforce;
    if (solutionName.length()>0) {
        // Solution from repository (obtained previously)
        if (!solPtr) {
            // No nodesets
            nrSolver.forces(1).clear();
            Simulator::wrn() << "Warning, solution '"+solutionName+"' not found. No user nodesets applied.\n";
        } else {
            // Nodesets from solution repository
            if (!nrSolver.setForces(1, *solPtr, strictforce, errors)) {
                // Abort if strictforce is set (setForces has pushed the detail)
                if (strictforce) {
                    return false;
                }
            }
        }
    } else {
        // No nodesets, clear slot
        nrSolver.forces(1).clear();
    }

    // Rebuild NR solver structures
    auto n = circuit.unknownCount();
    if (!nrSolver.rebuild(n*nt, errors)) {
        errors.push(HbSolverBuildFailed{});
        return false;
    }
    
    return true;
}

std::tuple<bool, bool, bool, bool> HBCore::runSolver(bool continuePrevious, ErrorConsumer& errors) {
    // Each solver run starts with an empty error stack
    errors.clear();

    auto& options = circuit.simulatorOptions().core();
    // Assume no initial state given, start with standard initial point. 
    // Coherence information is set by an.cpp and homotopy. 
    // They are responsible for detecting topology changes/rebuilds. 
    // Homotopy sweeps parameters that do not cause topology changes/rebuilds. 
    bool runInContinueMode = false;
    // Handle continuation
    if (continuePrevious) {
        // Continue mode
        if (continueState &&
            continueState->valid && continueState->coherent &&
            continueState->solution.typeTag()==solutionTag &&
            continueState->solution.cxValues().size()==circuit.unknownCount()*spurs_.spectrum().size() &&
            continueState->solution.spurs().spectrum().size()==spurs_.spectrum().size()
        ) {
            // Continue a state
            // State is valid, coherent, its lengths match those of the solver vectors, 
            // and the spurs structure is identical to the analysis spurs structure. 
            // Restore current state
            // Solution values are complex, unpack them in a real vector of re DC + re/im magnitudes
            auto& data = continueState->solution.cxValues();
            auto& dest = solution.vector();
            auto n = circuit.unknownCount();
            auto nf = spurs_.spectrum().size();
            auto nt = timepoints.size();
            for(decltype(n) i=0; i<n; i++) {
                auto srcOrigin = i*nf;              // stored spectrum, no bucket
                auto destOrigin = (i+1)*nt;         // solution vector, nt-wide bucket
                dest[destOrigin] = data[srcOrigin].real();
                for(decltype(nf) k=1; k<nf; k++) {
                    auto base = destOrigin + 1 + (k-1)*2;
                    dest[base] = data[srcOrigin+k].real();
                    dest[base+1] = data[srcOrigin+k].imag();
                }
            }

            runInContinueMode = true;
            // No forces applied
            nrSolver.enableForces(0, false);
            nrSolver.enableForces(1, false);
            if (options.hb_debug>1) {
                Simulator::dbg() << "HB using ordinary continue mode with stored analysis state.\n";
            }
            // Forced bypass is not allowed
            commons.requestForcedBypass = false;
        } else if (
            continueState && continueState->valid &&
            continueState->solution.typeTag()==solutionTag
        ) {
            // Continue a state
            // Stored analysis state is valid, but not coherent with current circuit, 
            // its lengths may not match those of the solver vectors. 
            // Use forces to continue, but set no initial states vector nor initial solution. 
            // Ignore forces conflicts arising from stored solution. 
            // There should be no such conflicts as we are applying forces to nodes only, not node deltas. 
            nrSolver.setForces(0, continueState->solution, false, errors);
            nrSolver.enableForces(0, true);
            // Disable user-specified forces (nodesets)
            nrSolver.enableForces(1, false);
            if (options.hb_debug>1) {
                Simulator::dbg() << "HB using forced continue mode with stored analysis state.\n";
            }
            // Forced bypass is not allowed
            commons.requestForcedBypass = false;
        } else {
            // Do not continue a state (either not provided or not valid)
            // Continue with whatever is in solution and states vector
            runInContinueMode = true;
            // No forces applied
            nrSolver.enableForces(0, false);
            nrSolver.enableForces(1, false);
            if (options.hb_debug>1) {
                Simulator::dbg() << "HB using ordinary continue mode with previous solution.\n";
            }
            // Forced bypass is not allowed
            commons.requestForcedBypass = false;
        }
        // Continue state is spent after first use
        continueState = nullptr;
    } else {
        // Continue mode not requested
        // Disable continuation forces in slot 0
        nrSolver.enableForces(0, false);

        // Apply forces specified by user in slot 1 (nodeset parameter)
        nrSolver.enableForces(1, true); 

        // Forced bypass is not allowed
        commons.requestForcedBypass = false;
        
        if (options.hb_debug>1) {
            Simulator::dbg() << "HB using standard initial solution with forced nodesets.\n";
        }
    }

    auto converged = nrSolver.run(runInContinueMode, errors);
    auto abort = nrSolver.checkFlags(HBNRSolver::Flags::Abort);
    auto finish = nrSolver.checkFlags(HBNRSolver::Flags::Finish);
    auto stop = nrSolver.checkFlags(HBNRSolver::Flags::Stop);

    return std::make_tuple(converged, abort, finish, stop);
}

Int HBCore::iterations() const {
    return nrSolver.iterations();
}

Int HBCore::iterationLimit(bool continuePrevious) const {
    return continuePrevious ? nrSettings.itlimCont : nrSettings.itlim;
}

CoreCoroutine HBCore::coroutine(bool continuePrevious, ErrorConsumer& errors) {
    initProgress(1, 0);


    // Unlock delays, allow delay change
    delayLines_.clearChanged();
    delayLines_.lock(false);
    
    auto& options = circuit.simulatorOptions().core();
    converged_ = false;
    bool leave = false;
    bool tried = false;
    auto debug = options.hb_debug;
    auto n = circuit.unknownCount(); 
    auto nb = timepoints.size();

    // Make sure structures are large enough (solution carries an nb-wide bucket)
    solution.upsize(2, (n+1)*nb);
    
    if (debug>0) {
        Simulator::dbg() << "Starting HB analysis.\n";
    }

    // Run solver (time domain formulation)
    // Initial plain HB
    auto skipinitial = options.hb_skipinitial;
    if (!skipinitial) {
        tried = true;
        std::tie(converged_, leave, std::ignore, std::ignore) = runSolver(continuePrevious, errors);
        if (!converged_) {
            errors.push(HbInitialFailed{});
        }
        if (debug>0) {
            if (converged_) {
                Simulator::dbg() << "HB core algorithm converged in " << std::to_string(nrSolver.iterations()) << " NR iteration(s).\n";
            } else {
                Simulator::dbg() << "HB core algorithm failed to converge in " << std::to_string(nrSolver.iterations()) << " NR iteration(s).\n";
            }
        }
    }

    // Try homotopy
    homotopySteps = 0;
    if (!converged_ && !leave && options.hb_homotopy.size()>0) {
        Homotopy* homotopy;
        for(auto it : options.hb_homotopy) {
            if (it==Homotopy::src) {
                if (debug>0) {
                    Simulator::dbg() << "Trying source stepping.\n";
                }
                homotopy = new SourceStepping(circuit, *this);
            } else {
                if (debug>0) {
                    Simulator::dbg() << "Unknown homotopy '"+std::string(it)+"'.\n";
                }
                homotopy = nullptr;
            }
            if (!homotopy) {
                continue;
            }
            // Run
            tried = true;
            std::tie(converged_, leave, std::ignore, std::ignore) = homotopy->run(errors);
            homotopySteps += homotopy->stepCount();
            if (debug>0) {
                if (converged_) {
                    Simulator::dbg() << "Homotopy converged in " << std::to_string(homotopy->stepCount()) << " step(s).\n";
                } else {
                    Simulator::dbg() << "Homotopy failed to converge in " << std::to_string(homotopy->stepCount()) << " step(s).\n";
                }
            }
            delete homotopy;
            if (leave || converged_) {
                break;
            }
        }
        if (!converged_) {
            errors.push(HbHomotopyFailed{homotopySteps});
        }
    }

    if (!leave) {
        // Did not leave early
        if (!tried) {
            // No algorithm tried
            errors.push(HbNoAlgorithm{});
        } else if (converged_) {
            // Tried and converged, write results
            if (outfile && params.write) {
                if (!writeOutputPoints(errors)) {
                    converged_ = false;
                }
            }
        }
    } else {
        // Leaving early, did not converge
        // Add a status message one level higher
        converged_ = false;
    }
    
    setProgress(1);

    // std::cout << "spectrum\n";
    // int i=0;
    // for(auto it : solutionFD) {
    //     std::cout << "  " << i << " " << it << "\n";
    //     i++;
    // }

    // nrSolver.dumpSolution(std::cout, solution.data(), "  ");

    if (!converged_) {
        co_yield CoreState::Aborted;
    }
}

// Runs analysis to the end, ignores Stopped, does not return information on 
// whether Finished/Stopped was encountered
bool HBCore::run(bool continuePrevious, ErrorConsumer& errors) {
    auto c = coroutine(continuePrevious, errors);
    bool ok = true;
    while (!c.done()) {
        if (c.resume()==CoreState::Aborted) {
            ok = false;
            break;
        }
        // Core never yields Finished
    }
    return ok;
}


void HBCore::dump(std::ostream& os) const {
    AnalysisCore::dump(os);
    os << "  Results\n";
    auto n = circuit.unknownCount();
    auto nf = spurs_.spectrum().size();
    for(decltype(n) i=0; i<n; i++) {
        auto rn = circuit.reprNode(i);
        for(decltype(nf) k=0; k<nf; k++) {
            auto c = solutionFD[i*nf+k];
            os << "    " << rn->name() << "@" << spurs_.spectrum()[k] << "Hz : " << c.real();
            if (c.imag()>=0) {
                os << "+";
            }
            os << c.imag();
            os << "i\n";
        }
    }
}

bool HBCore::test() {
    Status s;
    ErrorConsumer errors(s);
    bool ok = true;

    HBParameters p;
    p.freq = {1000, 100000};
    p.nharm = 4;
    p.truncate = "diamond";
    p.sample = "random";
    p.samplefac = 4;

    // Dummy strutures
    OutputDescriptorResolver dummyResolver;
    CommonData dummyCommons;
    CSCBlockSparseRealMatrix jacColoc;
    CSCBlockSparseRealMatrix bsjac;
    VectorRepository<double> sol;
    ParserTables tab;
    Circuit dummyCircuit(tab);
    DelayLines dummyDelayLines;
    DelayMatrixBindings<DenseMatrixView<double>> dummyDelayBindings;

    HBCore hb(dummyResolver, p, dummyCircuit, dummyCommons, jacColoc, bsjac, sol, dummyDelayLines, dummyDelayBindings);

    if (ok && !hb.buildGrid(errors)) {
        ok = false;
        std::cout << "Failed to build grid: " << s.message() << "\n";
    }
    
    if (ok && !hb.buildColocation(errors)) {
        ok = false;
        std::cout << "Failed to select colocation points: " << s.message() << "\n";
    } 
    
    if (ok && !hb.buildAPFT(errors)) {
        ok = false;
        std::cout << "Failed to build APFT: " << s.message() << "\n";
    }

    if (ok) {
        double delta;
        auto n = hb.timepoints.size();
        DenseMatrix<double> result(n, n);

        // APFT*IAPFT
        hb.APFT.multiply(hb.IAPFT, result);

        // Create vector of ones of length n
        // Then add it with factor -1 to the diagonal
        // Avoid creating identity matrix
        std::vector<double> ones(n, 1.0);
        result.diagonal().addScaled(VectorView(ones), -1.0);
        delta = result.maxAbs();
        std::cout << "APFT * IAPFT - I :: delta = " << delta << "\n";
        std::cout << "\n";
        if (delta>1e-12) {
            ok = false;
            std::cout << "IAPFT inverse failed\n";
        }

        // APFT of first non zero frequency cosine
        std::vector<double> v(n, 0.0);
        std::vector<double> vres(n, 0.0);
        auto f = hb.spurs_.spectrum()[1];
        auto mag = 10;
        for(size_t i=0; i<n; i++) {
            auto t = hb.timepoints[i];
            v[i] = mag*std::cos(2*std::numbers::pi*f*t);
        }

        auto vv = VectorView<double>(v);
        auto vvres = VectorView<double>(vres);
        hb.APFT.multiply(vv, vvres);
        auto norm = vvres.maxAbs();
        std::cout << "APFT of cosine at f1\n";
        vvres.dump(std::cout);
        std::cout << "\n";
        for(size_t i=0; i<n; i++) {
            if (
                (i==1 && std::abs(vvres[i]-mag)/norm>1e-12) ||
                (i!=1 && std::abs(vvres[i])/norm>1e-12)
            ) {
                ok = false;
                std::cout << "APFT failed\n";
                break;
            }
        }
    }

    if (!ok) {
        std::cout << "HB core test failed.\n";
    }

    return ok;
}

}
