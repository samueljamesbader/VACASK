#include <cstddef>
#include <cstdlib>
#include <new>
#include <algorithm>
#include "osdidevice.h"
#include "osdimodel.h"
#include "osdiinstance.h"
#include "parseroutput.h"
#include "circuit.h"
#include "simulator.h"
#include "common.h"


namespace NAMESPACE {

OsdiDevice::OsdiDevice(OsdiFile* of, int descriptorIndex, Id asName, Loc location, Status &s) 
    : Device(asName ? asName : Id(of->deviceIdentifier(descriptorIndex)), location), osdiFile(of), index_(descriptorIndex) {
    descriptor_ = of->deviceDescriptor(descriptorIndex);
    setFlags(Flags::IsValid);
    if (osdiFile->allowsBypass(index_)) {
        setFlags(Flags::Bypassable);
    }
    if (absdelayCount()>0) {
        setFlags(Flags::Absdelay);
    }
    if (osdiFile->variableAbsdelay(index_)) {
        setFlags(Flags::VariableAbsdelay);
    }
    if (osdiFile->usesAbstime(index_)) {
        setFlags(Flags::UsesAbstime);
    }
    if (hasHiddenState()) {
        setFlags(Flags::HiddenState);
    }
    if (hasGatedGlobalEvents()) {
        setFlags(Flags::GatedGlobalEvents);
    }
    if (hasFinalStep()) {
        setFlags(Flags::FinalStep);
    }
    buildLoadPrefetchOffsets();
}

void OsdiDevice::buildLoadPrefetchOffsets() {
    // Collect byte ranges in instance core that load reads, one offset per cache line
    std::vector<uint32_t> offs;
    auto addRange = [&](uint32_t start, size_t size) {
        if (start==UINT32_MAX || size==0) {
            return;
        }
        for(size_t o=start; o<start+size; o+=cacheLineSize) {
            offs.push_back(o);
        }
        offs.push_back(start+size-1);
    };
    auto d = descriptor_;
    // Node mapping (residual loads)
    addRange(d->node_mapping_offset, d->num_nodes*sizeof(uint32_t));
    // Resistive Jacobian pointers
    addRange(d->jacobian_ptr_resist_offset, d->num_jacobian_entries*sizeof(double*));
    // Reactive Jacobian pointers
    for(uint32_t i=0; i<d->num_jacobian_entries; i++) {
        addRange(d->jacobian_entries[i].react_ptr_off, sizeof(double*));
    }
    // Residuals and linearized rhs (also read by loadCore)
    for(uint32_t i=0; i<d->num_nodes; i++) {
        auto& n = d->nodes[i];
        addRange(n.resist_residual_off, sizeof(double));
        addRange(n.react_residual_off, sizeof(double));
        addRange(n.resist_limit_rhs_off, sizeof(double));
        addRange(n.react_limit_rhs_off, sizeof(double));
    }
    // One offset per cache line
    std::sort(offs.begin(), offs.end());
    loadPrefetchOffsets_.clear();
    for(auto o : offs) {
        if (loadPrefetchOffsets_.empty() || o/cacheLineSize!=loadPrefetchOffsets_.back()/cacheLineSize) {
            loadPrefetchOffsets_.push_back(o);
        }
    }
}

bool OsdiDevice::operator==(const Device& other) const & {
    const OsdiDevice* devOther = dynamic_cast<const OsdiDevice*>(&other);
    if (devOther && devOther->osdiFile==osdiFile && devOther->index_==index_) {
        return true;
    }
    return false;
}

Model* OsdiDevice::createModel(Circuit& circuit, Instance* parentInstance, RpnEvaluator& evaluator, const PTModel& parsedModel, Status& s) {
    auto name = parsedModel.name();

    // If we have a hierarchical parent translate name
    if (parentInstance) {
        name = parentInstance->translate(name);
    }

    // Create model
    auto* model = new OsdiModel(this, name, parentInstance, parsedModel, s);
    if (!model->checkFlags(Model::Flags::IsValid)) {
        s.extend(parsedModel.location());
        delete model;
        return nullptr;
    }

    // Add to modelMap of circuit
    if (!circuit.add(model, s)) {
        delete model;
        return nullptr;
    }

    // Set model's parameters, use the evaluator whose latest context is the parent instance's context
    RpnEvaluationNetlistContext ctx(MCData::CtxType::Model, model->name());
    auto [ok, changed] = model->setParameters(
        parsedModel.parameters(), evaluator, ctx, s,
        circuit.simulatorOptions().core().unknownParameterPolicy()
    );
    if (!ok) {
        return nullptr;
    }

    return model;
}

bool OsdiDevice::freeValues(void* coreMod, void* coreInst) {
    OsdiFile::OsdiFlags flags = ACCESS_FLAG_SET;
    if (coreInst) {
        flags |= ACCESS_FLAG_INSTANCE;
    }
    
    if (coreInst) {
        // Free allocated parameters in instance structure
        for(auto osdiId : osdiFile->allocatedInstanceParameterIds(index_)) {
            if (auto [ok, given] = parameterGiven(osdiId, coreMod, coreInst); !ok || !given) {
                continue;
            }
            auto t = parameterType(osdiId);
            // Only need to free strings, vectors are preallocated in instance core structure
            switch (t) {
                case Value::Type::String: {
                    // TODO: handle string vectors
                    auto ptr = (char**)(descriptor_->access(coreInst, coreMod, osdiId, flags));
                    free(*ptr);
                    break;
                }
            }
        }
    } else {
        // Free allocated parameters in model structure
        for(auto osdiId : osdiFile->allocatedModelParamemeterIds(index_)) {
            if (auto [ok, given] = parameterGiven(osdiId, coreMod, coreInst); !ok || !given) {
                continue;
            }
            auto t = parameterType(osdiId);
            // Only need to free strings, vectors are preallocated in model core structure
            switch (t) {
                case Value::Type::String: {
                    // TODO: handle string vectors
                    auto ptr = (char**)(descriptor_->access(nullptr, coreMod, osdiId, flags));
                    free(*ptr);
                    break;
                }
            }
        }
    }
    return true;
}

std::tuple<bool,bool> OsdiDevice::writeParameter(OsdiFile::OsdiParameterId osdiId, void* coreMod, void* coreInst, const Value& v, Status& s) {
    // Check index
    if (osdiId>=osdiIdCount()) {
        s.set(Status::Range, std::string("OSDI parameter id=")+std::to_string(osdiId)+" out of range.");
        return std::make_tuple(false, false);
    }

    // Check kind
    if (!coreInst && !isModelParameter(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is not a model parameter.");
        return std::make_tuple(false, false);
    }

    if (coreInst && !isInstanceParameter(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is not an instance parameter.");
        return std::make_tuple(false, false);
    }

    if (coreInst && isOutvar(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is an output variable and cannot be written.");
        return std::make_tuple(false, false);
    }

    // Get type
    auto t = parameterType(osdiId);
    if (t!=Value::Type::Int && t!=Value::Type::Real && t!=Value::Type::String) {
        s.set(Status::Unsupported, std::string("OSDI parameter id=")+std::to_string(osdiId)+" has unsupported type ("+Value::typeCodeToName(t)+").");
        return std::make_tuple(false, false);
    }

    // Convert value
    const Value* vwrite = &v;
    Value vconv;
    if (v.type()!=t) {
        vconv = v;
        if (!vconv.convertInPlace(t, s)) {
            s.extend(std::string("Value conversion failed for OSDI parameter id=")+std::to_string(osdiId)+".");
            return std::make_tuple(false, false);
        }
        vwrite = &vconv;
    }

    // Write
    OsdiFile::OsdiFlags flags = ACCESS_FLAG_SET;
    if (coreInst) {
        flags |= ACCESS_FLAG_INSTANCE;
    }
    bool changed = false;
    switch (t) {
        case Value::Type::Int: {
            auto ptr = (int*)(descriptor_->access(coreInst, coreMod, osdiId, flags));
            changed = *ptr != vwrite->val<const Int>();
            *ptr = vwrite->val<const Int>();
            break;
        }
        case Value::Type::Real: {
            auto ptr = (double*)(descriptor_->access(coreInst, coreMod, osdiId, flags));
            changed = *ptr != vwrite->val<const Real>();
            *ptr = vwrite->val<const Real>();
            break;
        }
        case Value::Type::String: {
            auto [ok, wasGiven] = parameterGiven(osdiId, coreMod, coreInst, s);
            if (!ok) {
                return std::make_tuple(false, false);
            }
            auto ptr = (char**)(descriptor_->access(coreInst, coreMod, osdiId, flags));
            auto& src = vwrite->val<const String>();
            // Check for change
            changed = !wasGiven || !*ptr || (src != *ptr);
            // Free old value and allocate new
            if (wasGiven) {
                free(*ptr);
            }
            *ptr = static_cast<char*>(malloc(src.size()+1));
            // Out of memory: fail loudly rather than dereferencing nullptr below.
            if (!*ptr) {
                throw std::bad_alloc();
            }
            // Copy data
            size_t i;
            for(i=0; i<src.size(); i++) {
                (*ptr)[i] = src.c_str()[i];
            }
            (*ptr)[i] = 0;
            break;
        }
    }
    
    return std::make_tuple(true, changed);
}

bool OsdiDevice::readParameter(OsdiFile::OsdiParameterId osdiId, void* coreMod, void* coreInst, Value& v, Status& s) const {
    // Check index
    if (osdiId>=osdiIdCount()) {
        s.set(Status::Range, std::string("OSDI parameter id=")+std::to_string(osdiId)+" out of range.");
        return false;
    }

    // Check kind
    if (!coreInst && !isModelParameter(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is not a model parameter.");
        return false;
    }

    if (coreInst && !(isInstanceParameter(osdiId) || isOutvar(osdiId))) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is not an instance parameter or output variable.");
        return false;
    }

    // Get type
    auto t = parameterType(osdiId);
    if (t!=Value::Type::Int && t!=Value::Type::Real && t!=Value::Type::String) {
        s.set(Status::Unsupported, std::string("OSDI parameter id=")+std::to_string(osdiId)+" has unsupported type ("+Value::typeCodeToName(t)+").");
        return false;
    }

    // Read
    OsdiFile::OsdiFlags flags = ACCESS_FLAG_READ;
    if (coreInst) {
        flags |= ACCESS_FLAG_INSTANCE;
    }
    switch (t) {
        case Value::Type::Int: {
            auto ptr = (int*)(descriptor_->access(coreInst, coreMod, osdiId, flags));
            v = Int(*ptr);
            break;
        }
        case Value::Type::Real: {
            auto ptr = (double*)(descriptor_->access(coreInst, coreMod, osdiId, flags));
            v = Real(*ptr);
            break;
        }
        case Value::Type::String: {
            auto ptr = (char**)(descriptor_->access(coreInst, coreMod, osdiId, flags));
            // Should not be null, but anyway
            if (*ptr) {
                v = std::move(std::string(*ptr));
            } else {
                v = "";
            }
            break;
        }
    }
    
    return true;
}

std::tuple<bool, bool> OsdiDevice::parameterGiven(OsdiFile::OsdiParameterId osdiId, void* coreMod, void* coreInst, Status& s) const {
    // Check index
    if (osdiId>=osdiIdCount()) {
        s.set(Status::Range, std::string("OSDI parameter id=")+std::to_string(osdiId)+" out of range.");
        return std::make_tuple(false, false);
    }

    // Check kind
    if (!coreInst && !isModelParameter(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is not a model parameter.");
        return std::make_tuple(false, false);
    }

    if (coreInst && !isInstanceParameter(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is not an instance parameter.");
        return std::make_tuple(false, false);
    }

    if (coreInst && isOutvar(osdiId)) {
        s.set(Status::NotFound, std::string("OSDI parameter id=")+std::to_string(osdiId)+" is an output variable and cannot be given.");
        return std::make_tuple(false, false);
    }

    // Get given flag
    bool flag;
    if (coreInst) {
        // Instance
        flag = (bool)(descriptor_->given_flag_instance(coreInst, osdiId));
    } else {
        // Model
        flag = (bool)(descriptor_->given_flag_model(coreMod, osdiId));
    }

    return std::make_tuple(true, flag);
}

std::tuple<bool, bool, bool> OsdiDevice::setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s) {
    bool unknownsChanged = false;
    bool sparsityChanged = false;
    const auto& opt = circuit.simulatorOptions().core();
    OsdiSimParas sp;

    // Allocate tables on stack
    double dblArray[numSimParas];
    char* chrPtrArray[numSimStrParas];
    
    populateSimParas(sp, opt, commons, dblArray, chrPtrArray);
    for(auto model : models()) {
        // Verilog-A $temperature is in K, convert the value given by options (in C)
        auto [ok, tmpUnknowns, tmpSparsity] = static_cast<OsdiModel*>(model)->setupWrapper(circuit, sp, opt.temp+273.15, force, forceHiddenState, devReq, s);
        unknownsChanged |= tmpUnknowns;
        sparsityChanged |= tmpSparsity;
        if (!ok) {
            return std::make_tuple(false, unknownsChanged, sparsityChanged);
        }
        
    }
    return std::tuple(true, unknownsChanged, sparsityChanged);
}

bool OsdiDevice::setStaticTolerances(Circuit& circuit, CommonData& commons, Status& s) {
    for(auto model : models()) {
        if (model->instanceCount()==0) {
            continue;
        }
        for(auto instance : model->instances()) {
            if (!static_cast<OsdiInstance*>(instance)->setStaticTolerancesCore(circuit, commons, s)) {
                return false;
            }
        }
    }
    return true;
}

bool OsdiDevice::collapseNodes(Circuit& circuit, Status& s) {
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            if (!static_cast<OsdiInstance*>(instance)->collapseNodesCore(circuit, s)) {
                return false;
            }
            
        }
    }
    return true;
}

bool OsdiDevice::populateStructures(Circuit& circuit, Status& s) {
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            // std::cout << std::string(name()) << " " << std::string(model->name()) << " " << std::string(instance->name()) << "\n";
            if (!static_cast<OsdiInstance*>(instance)->populateStructuresCore(circuit, s)) {
                return false;
            }
        }
    }
    return true;
}

bool OsdiDevice::bind(
    Circuit& circuit, 
    CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
    CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
    DelayLines* delayLines, 
    ErrorConsumer& ec
) {
    // Call bind() for all instances
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            if (!static_cast<OsdiInstance*>(instance)->bindCore(
                circuit, 
                matResist, compResist, mepResist, 
                matReact, compReact, mepReact, 
                delayLines, 
                ec
            )) {
                return false;
            }
        }
    }
    return true;
}



bool OsdiDevice::evalAndLoad(Circuit& circuit, CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, ErrorConsumer& errors, Device::EvalPtr from, Device::EvalPtr to) {
    auto& opt = circuit.simulatorOptions().core();
    OsdiSimInfo simInfo;

    // Allocate tables on stack
    // Need to do this in the top level block because otherwise
    // it gets freed as soon as we leave the block.
    double dblArray[numSimParas];
    char* chrPtrArray[numSimStrParas];
    
    if (evalSetup) {
        populateSimParas(simInfo.paras, opt, commons, dblArray, chrPtrArray);
        simInfo.abstime = evalSetup->time;
        simInfo.dt = evalSetup->dt;
        simInfo.prev_solve = evalSetup->oldSolution;

        simInfo.flags = 0;
        if (evalSetup->evaluateResistiveJacobian) {
            simInfo.flags |= CALC_RESIST_JACOBIAN;
        }
        if (evalSetup->evaluateReactiveJacobian) {
            simInfo.flags |= CALC_REACT_JACOBIAN;
        }
        if (evalSetup->evaluateResistiveResidual) {
            simInfo.flags |= CALC_RESIST_RESIDUAL; 
        }
        if (evalSetup->evaluateReactiveResidual) {
            simInfo.flags |= CALC_REACT_RESIDUAL; 
        }
        if (evalSetup->evaluateLinearizedResistiveRhsResidual) {
            simInfo.flags |= CALC_RESIST_LIM_RHS; 
        }
        if (evalSetup->evaluateLinearizedReactiveRhsResidual) {
            simInfo.flags |= CALC_REACT_LIM_RHS; 
        }
        if (evalSetup->evaluateNoise) {
            simInfo.flags |= CALC_NOISE; 
        }
        if (evalSetup->evaluateOutvars) {
            simInfo.flags |= CALC_OP; 
        }
        
        if (evalSetup->enableLimiting) {
            simInfo.flags |= ENABLE_LIM; 
        }
        if (evalSetup->initializeLimiting) {
            simInfo.flags |= INIT_LIM;
        }

        if (evalSetup->staticAnalysis) {
            simInfo.flags |= ANALYSIS_STATIC;
        }
        if (evalSetup->dcAnalysis) {
            simInfo.flags |= ANALYSIS_DC;
        }
        if (evalSetup->acAnalysis) {
            simInfo.flags |= ANALYSIS_AC;
        }
        if (evalSetup->tranAnalysis) {
            simInfo.flags |= ANALYSIS_TRAN;
        }
        if (evalSetup->noiseAnalysis) {
            simInfo.flags |= ANALYSIS_NOISE;
        }
        if (evalSetup->nodesetEnabled) {
            simInfo.flags |= ANALYSIS_NODESET;
        }
        if (evalSetup->icEnabled) {
            simInfo.flags |= ANALYSIS_IC;
        }
        if (evalSetup->initialStep) {
            simInfo.flags |= INITIAL_STEP;
        }
        if (evalSetup->finalStep) {
            simInfo.flags |= FINAL_STEP;
        }
    }

    // Instance data is too large to stay cached, so prefetch the next instance in
    // the load-only pass and in the serial eval+load pass
    bool prefetch = loadSetup!=nullptr;

    // For prevents from falling off the cliff
    auto nMod = models().size();
    for(size_t iMod=from.model; iMod<nMod; iMod++) {
        auto& model = models()[iMod];
        if (model->instanceCount()>0) {
            size_t i1 = (from.model==iMod) ? from.instance : 0;
            size_t i2 = (to.model==iMod) ? (to.instance) : (model->instances().size());
            // For prevents from falling off the cliff
            i2 = std::min(model->instances().size(), i2);
            auto& insts = model->instances();
            for(size_t iInst=i1; iInst<i2; iInst++) {
                if (prefetch) {
                    // Instance object two ahead (first two lines hold model, flags, core pointer)
                    if (iInst+2<i2) {
                        auto p = reinterpret_cast<const char*>(insts[iInst+2]);
                        prefetchRead(p);
                        prefetchRead(p+cacheLineSize);
                    }
                    // Core data one ahead (its instance object was prefetched in previous iteration)
                    if (iInst+1<i2) {
                        auto c = static_cast<const char*>(static_cast<OsdiInstance*>(insts[iInst+1])->core());
                        // Eval also touches the head of core, which the load offsets may not cover
                        if (evalSetup && !loadPrefetchOffsets_.empty() && loadPrefetchOffsets_.front()>=cacheLineSize) {
                            prefetchRead(c);
                        }
                        for(auto off : loadPrefetchOffsets_) {
                            prefetchRead(c+off);
                        }
                    }
                }
                // Check for exit
                auto& instance = insts[iInst];
                if (evalSetup && !static_cast<OsdiInstance*>(instance)->evalCore(circuit, commons, simInfo, *evalSetup, errors)) {
                    return false;
                }
                if (loadSetup) {
                    auto lst = static_cast<OsdiInstance*>(instance)->loadCore(circuit, commons, *loadSetup, errors);
                    if (!lst) {
                        return false;
                    }
                }
            }
        }
        // Just finished with the last model, exit
        if (to.model==iMod) {
            break;
        }
    }

    return true;
}

std::tuple<bool, double, Int> OsdiDevice::accept(Circuit& circuit, double time, double dt) {
    // Called only if device has hidden state (see Circuit::accept())
    OsdiSimInfo simInfo {};
    simInfo.abstime = time;
    simInfo.dt = dt;
    auto tr = transitions();
    bool hasTransitions = transitionCount()>0;
    auto& opt = circuit.simulatorOptions().core();
    bool debug = opt.tran_debug>0;
    double boundStep = std::numeric_limits<double>::infinity();
    Int discontinuity = -1;
    for(auto model : models()) {
        auto coreMod = static_cast<OsdiModel*>(model)->core();
        for(auto instance : model->instances()) {
            auto osdiInstance = static_cast<OsdiInstance*>(instance);
            descriptor_->accept(osdiInstance->core(), coreMod, &simInfo);
            if (hasTransitions) {
                auto [instBoundStep, instDiscontinuity] = osdiInstance->acceptTransitions(tr, time, dt, opt.tran_dflramp, debug);
                boundStep = std::min(boundStep, instBoundStep);
                if (instDiscontinuity>=0 && (discontinuity<0 || instDiscontinuity<discontinuity)) {
                    discontinuity = instDiscontinuity;
                }
            }
        }
    }
    return std::make_tuple(true, boundStep, discontinuity);
}

bool OsdiDevice::reset(Circuit& circuit, CommonData& commons, DeviceRequests* devReq, Status& s) {
    // Called only if device has hidden state (see Circuit::reset())
    const auto& opt = circuit.simulatorOptions().core();
    OsdiSimParas sp;

    // Allocate tables on stack
    double dblArray[numSimParas];
    char* chrPtrArray[numSimStrParas];

    populateSimParas(sp, opt, commons, dblArray, chrPtrArray);
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            // Force instance setup and hidden state init, Verilog-A $temperature is in K, convert the value given by options (in C)
            auto [ok, unknownsChanged, sparsityChanged] = static_cast<OsdiInstance*>(instance)->setupWrapper(circuit, sp, opt.temp+273.15, true, true, devReq, s);
            if (!ok) {
                return false;
            }
            // Circuit is consistent, reset must not change unknowns or sparsity
            if (unknownsChanged || sparsityChanged) {
                s.set(Status::InternalError, "Hidden state reset changed unknowns or sparsity of instance '"+std::string(instance->name())+"'.");
                return false;
            }
        }
    }
    return true;
}

void OsdiDevice::populateSimParas(OsdiSimParas& sp, const SimulatorOptions& opt, const CommonData& commons, double* dblArray, char** chrPtrArray) {
    // dblArray and chrPtrArray should be allocated on stack to save time
    // and sized numSimParas/numSimStrParas
    double* simParamValues = dblArray; 
    
    simParamValues[0] = 0; // iniLim
    // Because most Verilog-A devices use only gmin, we set it to internals gmin+gdev
    // Those that implement this properly will actually use 2x gdev when gdev!=0
    simParamValues[1] = commons.gmin + commons.gdev; 
    simParamValues[2] = commons.gdev; 
    // $simparam(tnom) should return the tnom value given by options (in C)
    // No conversion needed. 
    simParamValues[3] = opt.tnom;
    simParamValues[4] = opt.minr;
    simParamValues[5] = opt.scale;
    simParamValues[6] = commons.iteration;
    simParamValues[7] = Simulator::majorVersion;
    simParamValues[8] = Simulator::minorVersion;
    simParamValues[9] = commons.sourcescalefactor;
    
    simParamValues[10] = opt.reltol;
    simParamValues[11] = opt.vntol;
    simParamValues[12] = opt.abstol;
    simParamValues[13] = opt.chgtol;
    simParamValues[14] = opt.fluxtol;

    sp.names = const_cast<char**>(simParamNames); 
    sp.vals = simParamValues; 

    char** simStrParamValues = chrPtrArray; 
    
    simStrParamValues[0] = const_cast<char*>(commons.analysis_name.c_str());
    simStrParamValues[1] = const_cast<char*>(commons.analysis_type.c_str());
    simStrParamValues[2] = const_cast<char*>(Simulator::startupPath().c_str());

    sp.names_str = const_cast<char**>(simStrParamNames); 
    sp.vals_str = simStrParamValues;
}

void OsdiDevice::updateSimInfo(OsdiSimInfo& simInfo, EvalSetup& evalSetup) {
    simInfo.paras.vals[0] = evalSetup.initializeLimiting ? 1 : 0;
}

bool OsdiDevice::processInitInfo(Circuit& circuit, OsdiInitInfo& initInfo, const char* typeString, Id name, DeviceRequests* devReq, Status& s) const {
    // If no flags that cause the simulation to abort are set and no error is recorded, we are done
    if (!(initInfo.flags & EVAL_RET_FLAG_FATAL) && initInfo.num_errors==0) {
        return true; 
    }
    
    // Prepare message prefix
    std::string pfx = std::string(typeString)+" '"+std::string(name)+"'";

    // Add error messages to status
    for (OsdiFile::OsdiErrorIndex i=0; i<initInfo.num_errors; i++) {
        OsdiInitError *err = &(initInfo.errors[i]);
        switch (err->code) {
            case INIT_ERR_OUT_OF_BOUNDS: {
                char *param = descriptor_->param_opvar[err->payload.parameter_id].name[0];
                s.extend(pfx+": parameter '"+std::string(param)+"' is out of bounds.");
                break;
            }
            default:
                s.extend(pfx+": unknown OSDI error code "+std::to_string(err->code)+".");
                break;
        }
    }
    if (devReq && initInfo.num_errors>0) {
        if (devReq) {
            devReq->abort = true;
        }
    }

    // Must free list of errors, because we own it now
    // Use libc free() because it was allocated by libc malloc()
    if (initInfo.num_errors>0)
        free(initInfo.errors);

    // Handle flags
    if (devReq) {
        if (initInfo.flags & EVAL_RET_FLAG_FINISH) {
            devReq->finish = true;
        }
        if (initInfo.flags & EVAL_RET_FLAG_STOP) {
            devReq->stop = true;
        }
        if (initInfo.flags & EVAL_RET_FLAG_FATAL) {
            devReq->abort = true;
        }
    }
    bool error = initInfo.num_errors>0 || (initInfo.flags & EVAL_RET_FLAG_FATAL);

    if (initInfo.flags & EVAL_RET_FLAG_FATAL) {
        s.extend(pfx+": Fatal error during setup. Aborting simulation.");
    }

    if (error) {
        return false;
    } else {
        return true;
    }
}

void OsdiDevice::dump(int indent, std::ostream& os) const {
    // Nature formatter
    auto natref = [this](OsdiNatureRef ref) -> const std::string {
        switch (ref.ref_type) {
            case NATREF_NATURE: 
                if (auto nat = file()->nature(ref.index)) {
                    return nat->name;
                }
                break;
            case NATREF_DISCIPLINE_FLOW: 
            case NATREF_DISCIPLINE_POTENTIAL: 
                if (auto disc = file()->discipline(ref.index)) {
                    auto dname = disc->name;
                    if (ref.ref_type==NATREF_DISCIPLINE_FLOW) {
                        return std::string(dname)+".flow"; 
                    } else {
                        return std::string(dname)+".potential";
                    }
                }
                break;
        }
        return "<none>";
    };
    
    auto tolToStr = [](NatureTolerance tol, int width) -> std::string {
        std::stringstream ss;
        ss << std::left << std::setw(width);
        ss.str(""); 
        if (std::isinf(tol.abstol)) {
            ss << "<none>";
        } else {
            ss << std::defaultfloat << tol.abstol;
        }
        return ss.str(); 
    };

    std::string pfx = std::string(indent, ' ');
    os << pfx << "OSDI device " << std::string(name()) << " : " << file()->fileName() << " : " << index_ << "\n";
    
    os << "  Flags:\n";
    if (descriptor_->module_flags & MODULEFLAG_ABSTIME) {
        os << "    uses $abstime\n";
    }
    if (descriptor_->bound_step_offset!=UINT32_MAX) {
        os << "    sets $bound_step\n";
    }
    if (absdelayCount()>0) {
        os << "    uses absdelay()\n";
    }
    if (hasHiddenState()) {
        os << "    has hidden state\n";
    }
    if (hasGatedGlobalEvents()) {
        os << "    has gated global events\n";
    }
    if (hasFinalStep()) {
        os << "    uses final_step\n";
    }
    if (discontinuityOffset()!=UINT32_MAX) {
        os << "    sets $discontinuity\n";
    }
    if (checkFlags(Device::Flags::Bypassable)) {
        os << "    bypassable\n";
    }

    if (descriptor_->num_nodes>0) {
        os << "  Nodes (terminals+internals=" << descriptor_->num_nodes << ", terminals=" << descriptor_->num_terminals << "):\n";
        for(OsdiFile::OsdiNodeIndex i=0; i<descriptor_->num_nodes; i++) {
            os << pfx << "    ";
            os << nodeName(i);
            if (descriptor_->nodes[i].is_flow) {
                os << " (flow)";
            }
            auto un = descriptor_->unknown_nature[i];
            auto rn = descriptor_->residual_nature[i];
            os << ", " << natref(un) << " [" << descriptor_->nodes[i].units << "]";
            os << ", residual " << natref(rn) << " [" << descriptor_->nodes[i].residual_units << "]";
            if (descriptor_->nodes[i].resist_residual_off != UINT32_MAX) {
                os << ", resistive";
            }
            if (descriptor_->nodes[i].resist_limit_rhs_off != UINT32_MAX) {
                os << "+limiting";
            }
            if (descriptor_->nodes[i].react_residual_off != UINT32_MAX) {
                os << ", reactive";
            }
            if (descriptor_->nodes[i].react_limit_rhs_off != UINT32_MAX) {
                os << "+limiting";
            }
            
            os << "\n";
        }
        os << "  Absolute tolerances in Verilog-A mode:\n";
        for(OsdiFile::OsdiNodeIndex i=0; i<descriptor_->num_nodes; i++) {
            os << pfx << "    ";
            os << nodeName(i) << ":";
            auto [u, idtu, r, idtr] = file()->tolerances(index_, i);
            os << " abstol=" << tolToStr(u, 8) << " idt_abstol=" << tolToStr(idtu, 8);
            os << " res_abstol=" << tolToStr(r, 8) << " res_idt_abstol=" << tolToStr(idtr, 8);
            os << "\n";
        }
    }
    if (descriptor_->num_collapsible>0) {
        os << pfx << "  Collapsible node pairs:\n";
        for(ParameterIndex i=0; i<descriptor_->num_collapsible; i++) {
            auto n1 = descriptor_->collapsible[i].node_1;
            auto n2 = descriptor_->collapsible[i].node_2;
            os << pfx << "    " << descriptor_->nodes[n1].name;
            if (n2!=UINT32_MAX) {
                os << ", " << descriptor_->nodes[n2].name;
            } else {
                os << ", (ground)";
            }
            os << "\n";
        }
    }
    if (descriptor_->num_inputs>0) {
        os << pfx << "  Model inputs:\n";
        for(ParameterIndex i=0; i<descriptor_->num_inputs; i++) {
            auto n1 = descriptor_->inputs[i].node_1;
            auto n2 = descriptor_->inputs[i].node_2;
            os << pfx << "    ";
            if (n1!=UINT32_MAX) {
                os << nodeName(n1);
            } else {
                os << "(ground)";
            }
            if (n2!=UINT32_MAX) {
                os << " - " << nodeName(n2);
            } else {
                os << " - (ground)";
            }
            os << "\n";
        }
    }
    if (descriptor_->num_jacobian_entries>0) {
        os << pfx << "  Jacobian entries (";
        os << descriptor_->num_jacobian_entries << " nonzeros, ";
        os << descriptor_->num_resistive_jacobian_entries << " resistive, ";
        os << descriptor_->num_reactive_jacobian_entries << " reactive):\n";
        for(ParameterIndex i=0; i<descriptor_->num_jacobian_entries; i++) {
            auto& jac = descriptor_->jacobian_entries[i];
            auto n1 = jac.nodes.node_1;
            auto n2 = jac.nodes.node_2;
            os << pfx << "    (" << nodeName(n1) << ", " << nodeName(n2) << "): ";
            bool comma = false;
            if (jac.flags & JACOBIAN_ENTRY_RESIST) {
                comma = true;
                os << "resistive";
                if (jac.flags & JACOBIAN_ENTRY_RESIST_CONST) {
                    os << " constant";
                }
            } 
            if (jac.flags & JACOBIAN_ENTRY_REACT) {
                if (comma) {
                    os << ", ";
                }
                os << "reactive";
                if (jac.flags & JACOBIAN_ENTRY_REACT_CONST) {
                    os << " constant";
                }
            } 
            os << "\n";
        }
    }
    os << pfx << "  Number of internal states: " << descriptor_->num_states << "\n";
    if (modelParameterCount()>0) {
        os << pfx << "  Model parameters:\n";
        for(ParameterIndex i=0; i<modelParameterCount(); i++) {
            os << pfx << "    " << "id=" << modelOsdiParameterId(i) << ": " << std::string(modelParameterName(i));
            auto& p = descriptor_->param_opvar[modelOsdiParameterId(i)];
            os << ": \"" << p.description << "\"";
            if (p.num_alias>0) {
                os << "\n" << pfx << "      Aliases: ";
                for(OsdiFile::OsdiAliasIndex j=0; j<p.num_alias; j++) {
                    os << p.name[1+j] << " ";
                }
            }
            os << "\n";
        }
    }
    if (instanceParameterCount()>0) {
        os << pfx << "  Instance parameters:\n";
        for(ParameterIndex i=0; i<instanceParameterCount(); i++) {
            os << pfx << "   " << " id=" << instanceOsdiParameterId(i) << ": " << std::string(instanceParameterName(i));
            auto& p = descriptor_->param_opvar[instanceOsdiParameterId(i)];
            os << ": \"" << p.description << "\"";
            if (p.num_alias>0) {
                os << "\n" << pfx << "      Aliases: ";
                for(OsdiFile::OsdiAliasIndex j=0; j<p.num_alias; j++) {
                    os << p.name[1+j] << " ";
                }
            }
            os << "\n";
        }
    }
    if (outvarCount()>0) {
        os << pfx << "  Output variables:\n";
        for(ParameterIndex i=0; i<outvarCount(); i++) {
            os << pfx << "   " << " id=" << outvarOsdiParameterId(i) << ": " << std::string(outvarName(i));
            auto& p = descriptor_->param_opvar[outvarOsdiParameterId(i)];
            os << ": \"" << p.description << "\"";
            if (p.num_alias>0) {
                os << "\n" << pfx << "      Aliases: ";
                for(OsdiFile::OsdiAliasIndex j=0; j<p.num_alias; j++) {
                    os << p.name[1+j] << " ";
                }
            }
            os << "\n";
        }
    }
    if (noiseSourceCount()>0) {
        os << pfx << "  Noise contributions:\n";
        for(ParameterIndex i=0; i<noiseSourceCount(); i++) {
            auto [n1, n2] = noiseExcitation(i);
            os << pfx << "    " << std::string(noiseSourceName(i)) << " : "
               << ((n1!=UINT32_MAX) ? nodeName(n1) : "(ground)") << " - "
               << ((n2!=UINT32_MAX) ? nodeName(n2) : "(ground)") << "\n";
        }
    }
    os << pfx << "  Model structure size   : " << descriptor_->model_size << " bytes\n";
    os << pfx << "  Instance structure size: " << descriptor_->instance_size << " bytes\n";
}

}