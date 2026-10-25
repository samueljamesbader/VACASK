#ifndef __DEVBUILTIN_DEFINED
#define __DEVBUILTIN_DEFINED

#include "devbase.h"
#include "circuit.h"
#include "common.h"

namespace NAMESPACE {

// TODO: print instance should also print output variables

// Current status
// Virtual functions are marked with +
// Device
//   +Device::setup() -> Model::setupWrapper() -> Model::setupCore()
//                                                Instance::setupWrapper() -> Instance::setupCore()
//   +Device::setStaticTolerances() -> Instance::setStaticTolerancesCore()
//   +Device::evalAndLoad() -> Instance::evalCore()
//                             Instance::loadCore()
//   +preAnalysis() -> Model::preAnalysisCore()
//                     Instance::preAnalysisCore()
// Model
//   +Model::setup() -> Model::setupWrapper() -> Model::setupCore()
//                                               Instance::setupWrapper() -> Instance::setupCore()
// Instance
//   +Instance::setup() -> Instance::setupWrapper() -> Instance::setupCore()
//   +Instance::setStaticTolerances() -> Instance::setStaticTolerancesCore() -> Instance::setStaticTolerancesWorker()
//
// Specializations (+ means it must be specified)
//    Instance::setupCore()
//    Model::setupCore()
//    Model::preAnalysisCore()
//   +Instance::setStaticTolerancesCore()
//    Instance::preAnalysisCore()
//    Instance::collapseNodesCore()
//   +Instance::populateStructuresCore()
//   +Instance::bindCore()
//   +Instance::evalCore()
//   +Instance::loadCore()

template<typename ModelParams, typename InstanceParams, typename InstanceData> class BuiltinDevice : public Device {
public:
    BuiltinDevice(Id name, const Loc& location=Loc::bad); 
    
    BuiltinDevice           (const BuiltinDevice&)  = delete;
    BuiltinDevice           (      BuiltinDevice&&) = default;
    BuiltinDevice& operator=(const BuiltinDevice&)  = delete;
    BuiltinDevice& operator=(      BuiltinDevice&&) = default;

    bool operator==(const Device& other) const & override { return dynamic_cast<const BuiltinDevice<ModelParams, InstanceParams, InstanceData>*>(&other)!=nullptr; };
    bool isHierarchical() const override { return false; };
    std::tuple<bool, bool, bool> setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s=Status::ignore) override;
    bool setStaticTolerances(Circuit& circuit, CommonData& commons, Status& s=Status::ignore) override;
    bool collapseNodes(Circuit& circuit, Status& s=Status::ignore) override;
    bool populateStructures(Circuit& circuit, Status& s=Status::ignore) override;
    bool preAnalysis(Circuit& circuit, Status& s=Status::ignore) override;
    bool bind(
        Circuit& circuit, 
        CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
        CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
        DelayLines* delayLines, 
        ErrorConsumer& ec
    ) override;
    virtual bool evalAndLoad(Circuit& circuit, CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, ErrorConsumer& errors, Device::EvalPtr from=Device::EvalPtr::begin, Device::EvalPtr to=Device::EvalPtr::end) override;
    Model* createModel(Circuit& circuit, Instance* parentInstance, RpnEvaluator& evaluator, const PTModel& ptModel, Status& s=Status::ignore) override;
    bool isSource() const override { return false; };
    bool isVoltageSource() const override { return false; };
    void dump(int indent, std::ostream& os) const override; 

    // Extra flags set at construction
    static const Device::Flags extraFlags;

    // Terminal count, node names
    TerminalIndex terminalCount;
    std::vector<Id> nodeIds;

    // Build internals
    void defineInternals() {};
    void buildInternals();

    std::unordered_map<Id, TerminalIndex> nodeNameMap;
};


template<typename ModelParams, typename InstanceParams, typename InstanceData> class BuiltinModel : public Model {
public:
    using DeviceType = BuiltinDevice<ModelParams, InstanceParams, InstanceData>;

    BuiltinModel(
        DeviceType* device, Id name, Instance* parent, 
        const PTModel& parsedModel, Status& s=Status::ignore
    );
    
    BuiltinModel           (const BuiltinModel&)  = delete;
    BuiltinModel           (      BuiltinModel&&) = default;
    BuiltinModel& operator=(const BuiltinModel&)  = delete;
    BuiltinModel& operator=(      BuiltinModel&&) = default;

    ParameterIndex parameterCount() const override { return params.parameterCount(); };
    std::tuple<ParameterIndex, bool> parameterIndex(Id name) const override { return params.parameterIndex(name); };
    Id parameterName(ParameterIndex ndx) const override { return params.parameterName(ndx); };
    std::tuple<Value::Type,bool> parameterType(ParameterIndex ndx, Status& s=Status::ignore) const override { return params.parameterType(ndx, s); };
    bool getParameter(ParameterIndex ndx, Value& v, Status& s=Status::ignore) const override { return params.getParameter(ndx, v, s); };
    std::tuple<bool,bool> setParameter(ParameterIndex ndx, const Value& v, Status& s=Status::ignore) override { 
        auto [ok, changed] = params.setParameter(ndx, v, s); 
        if (changed) {
            setFlags(Flags::NeedsSetup);
        }
        return std::make_tuple(ok, changed);
    };
    std::tuple<bool, bool, bool> setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s=Status::ignore) override;
    Instance* createInstance(Circuit& circuit, Instance* parentInstance, RpnEvaluator& evaluator, Context* externalContext, const PTInstance& parsedInstance, InstantiationData& idata, Status& s=Status::ignore) override;
    void dump(int indent, std::ostream& os) const override;

    // Device access (as DeviceType)
    DeviceType* device() { return reinterpret_cast<DeviceType*>(device_); };
    const DeviceType* device() const { return reinterpret_cast<const DeviceType*>(device_); };
    
    // Wrapper for inlining setup functions
    std::tuple<bool, bool, bool> setupWrapper(Circuit& circuit, CommonData& commons, bool force, DeviceRequests* devReq, Status& s=Status::ignore);

    // Sets up this particular model
    // Define specialization in cpp file for each builtin device type
    bool setupCore(Circuit& circuit, CommonData& commons, DeviceRequests* devReq, Status& s=Status::ignore) { return true; }

    // Sets up this particular model
    // Define specialization in cpp file for each builtin device type
    bool preAnalysisCore(Circuit& circuit, Status& s=Status::ignore) { return true; };

private:
    IStruct<ModelParams> params;
};


// Dangling terminal policy: require all terminals to be connected
template<typename ModelParams, typename InstanceParams, typename InstanceData> class BuiltinInstance : public Instance {
public:
    using ModelType = BuiltinModel<ModelParams, InstanceParams, InstanceData>;

    friend ModelType::DeviceType;

    BuiltinInstance(Model* model, Id name, Instance* parent, const PTInstance& parsedInstance, Status &s=Status::ignore);
    
    BuiltinInstance           (const BuiltinInstance&)  = delete;
    BuiltinInstance           (      BuiltinInstance&&) = default;
    BuiltinInstance& operator=(const BuiltinInstance&)  = delete;
    BuiltinInstance& operator=(      BuiltinInstance&&) = default;

    ParameterIndex parameterCount() const override { return params.parameterCount(); };
    std::tuple<ParameterIndex, bool> parameterIndex(Id name) const override { return params.parameterIndex(name); };
    Id parameterName(ParameterIndex ndx) const override { return params.parameterName(ndx); };
    std::tuple<Value::Type,bool> parameterType(ParameterIndex ndx, Status& s=Status::ignore) const override { return params.parameterType(ndx, s); };
    bool getParameter(ParameterIndex ndx, Value& v, Status& s=Status::ignore) const override { return params.getParameter(ndx, v, s); };
    std::tuple<bool,bool> setParameter(ParameterIndex ndx, const Value& v, Status& s=Status::ignore) override { 
        auto [ok, changed] = params.setParameter(ndx, v, s); 
        if (changed) {
            setFlags(Flags::ParamsChanged);
        }
        return std::make_tuple(ok, changed);
    };
    std::tuple<ParameterIndex, bool> principalParameterIndex() const override { return std::make_tuple(0, false); };
    TerminalIndex staticNodeCount() const override { return model()->device()->nodeIds.size(); };
    TerminalIndex terminalCount() const override { return model()->device()->terminalCount; };
    std::tuple<TerminalIndex, bool> nodeIndex(Id name) const override {
        auto it = model()->device()->nodeNameMap.find(name);
        if (it!=model()->device()->nodeNameMap.end()) {
            return std::make_tuple(it->second, true);
        } else {
            return std::make_tuple(0, false);
        }
    };
    Id nodeName(TerminalIndex ndx) const override { return model()->device()->nodeIds[ndx]; };
    bool bindNode(TerminalIndex n, Node* node, bool dangling=false, Status& s=Status::ignore) override;
    Node* terminal(TerminalIndex n, Status& s=Status::ignore) const override;
    bool unbindTerminals(Circuit& circuit, Status& s=Status::ignore) override;
    bool unbindInternalNodes(Circuit& cir, Status& s=Status::ignore) override;
    std::tuple<bool, bool> subhierarchyChanged(Circuit& circuit, RpnEvaluator& evaluator, Status& s=Status::ignore) override { return std::make_tuple(true, false); }; 
    bool propagateParameters(Circuit& circuit, RpnEvaluator& evaluator, Status& s=Status::ignore) override { 
        if (checkFlags(Flags::ParamsChanged)) {
            clearFlags(Flags::ParamsChanged); 
            setFlags(Flags::NeedsSetup);
        }
        return true; 
    };
    bool deleteHierarchy(Circuit& circuit, Status& s=Status::ignore) override { return true; }; 
    bool buildHierarchy(Circuit& circuit, RpnEvaluator& evaluator, InstantiationData& idata, Status& s=Status::ignore) override { return true; };  
    std::tuple<EquationIndex,EquationIndex> sourceExcitation(Circuit& circuit) const override { return std::make_tuple(0, 0); };
    std::tuple<UnknownIndex,UnknownIndex> sourceResponse(Circuit& circuit) const override { return std::make_tuple(0, 0); };
    double scaledUnityExcitation() const override { return 1.0; };
    double responseScalingFactor() const override { return 1.0; };
    std::tuple<const ValueVector&, const RealVector&, const RealVector&> spur() const override { return {dummyValueVector, dummyRealVector, dummyRealVector}; };
    ParameterIndex outvarCount() const override { return data.parameterCount(); };
    std::tuple<ParameterIndex, bool> outvarIndex(Id name) const override { return data.parameterIndex(name); };
    Id outvarName(ParameterIndex ndx) const override { return data.parameterName(ndx); };
    std::tuple<Value::Type,bool> outvarType(ParameterIndex ndx, Status& s=Status::ignore) const override { return data.parameterType(ndx, s); };
    bool getOutvar(ParameterIndex ndx, Value& v, Status& s=Status::ignore) const override { return data.getParameter(ndx, v, s); };
    std::tuple<bool, OutputSource> outvarOutputSource(ParameterIndex ndx) const override { return std::make_tuple(false, OutputSource()); };
    virtual std::tuple<bool, bool, bool> setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s=Status::ignore);
    virtual bool setStaticTolerances(Circuit& circuit, CommonData& commons, Status& s=Status::ignore);
    void dump(int indent, const Circuit& circuit, std::ostream& os) const override;

    // Model access (as ModelType)
    ModelType* model() { return reinterpret_cast<ModelType*>(model_); };
    const ModelType* model() const { return reinterpret_cast<const ModelType*>(model_); };

    // Wrapper for inlining setup functions
    std::tuple<bool, bool, bool> setupWrapper(Circuit& circuit, CommonData& commons, bool force, DeviceRequests* devReq, Status& s=Status::ignore);

    // Static tolerances setup, no default behavior
    bool setStaticTolerancesCore(Circuit& circuit, CommonData& commons, Status& s=Status::ignore);
    
    // Sets up this particular instance
    // Define specialization in cpp file for each builtin device type
    std::tuple<bool, bool, bool> setupCore(Circuit& circuit, CommonData& commons, DeviceRequests* devReq, Status& s=Status::ignore) { return std::make_tuple(true, false, false); }; 

    // Sets up this particular model
    // Define specialization in cpp file for each builtin device type
    bool preAnalysisCore(Circuit& circuit, Status& s=Status::ignore) { return true; };
    bool collapseNodesCore(Circuit& circuit, Status& s) { return true; };

    // No default behavior for these functions
    bool populateStructuresCore(Circuit& circuit, Status& s=Status::ignore);
    bool bindCore(
        Circuit& circuit, 
        CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
        CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
        DelayLines* delayLines, 
        ErrorConsumer& ec
    );
    bool evalCore(Circuit& circuit, CommonData& commons, EvalSetup& evalSetup, ErrorConsumer& errors);
    bool loadCore(Circuit& circuit, CommonData& commons, LoadSetup& loadSetup, ErrorConsumer& errors);
        
protected:
    // Get Jacobian entry pointer
    void jacEntryPtr(double*& destination, EquationIndex e, UnknownIndex u, CSCMatrixAccess* mat, Component comp, const std::optional<MatrixEntryPosition>& mep);

    // Create internal nodes for unconnected terminals
    bool createNodesForUnconnectedTerminals(Circuit& circuit, Status& s=Status::ignore);

    // Check if all terminals are connected
    bool verifyTerminalsConnected(Status& s=Status::ignore);

    std::vector<Node*> nodes_;
    TerminalIndex connectedTerminalCount;
    IStruct<InstanceParams> params;
    IStruct<InstanceData> data;
};

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
BuiltinDevice<ModelParams, InstanceParams, InstanceData>::BuiltinDevice(Id name, const Loc& location) 
    : Device(name, location) {
    setFlags(extraFlags);
    defineInternals();
    buildInternals();
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
void BuiltinDevice<ModelParams, InstanceParams, InstanceData>::buildInternals() {
    TerminalIndex i=0;
    for(auto id : nodeIds) {
        nodeNameMap.insert({id, i});
        i++;
    }
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
std::tuple<bool, bool, bool> BuiltinDevice<ModelParams, InstanceParams, InstanceData>::setup(
    Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s
) {
    using ModelType = BuiltinModel<ModelParams, InstanceParams, InstanceData>;
    bool unknownsChanged = false;
    bool sparsityChanged = false;
    for(auto model : models()) {
        // This will set up model and all its instances
        auto [ok, tmpUnknowns, tmpSparsity] = static_cast<ModelType*>(model)->setupWrapper(circuit, commons, force, devReq, s);
        unknownsChanged |= tmpUnknowns;
        sparsityChanged |= tmpSparsity;
        if (!ok) {
            return std::make_tuple(false, unknownsChanged, sparsityChanged);
        }
        
    }
    return std::tuple(true, unknownsChanged, sparsityChanged);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinDevice<ModelParams, InstanceParams, InstanceData>::setStaticTolerances(
    Circuit& circuit, CommonData& commons, Status& s
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;
    for(auto model : models()) {
        if (model->instanceCount()==0) {
            continue;
        }
        for(auto instance : model->instances()) {
            if (!static_cast<InstanceType*>(instance)->setStaticTolerancesCore(circuit, commons, s)) {
                return false;
            }
        }
    }
    
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinDevice<ModelParams, InstanceParams, InstanceData>::preAnalysis(
    Circuit& circuit, Status& s
) {
    using ModelType = BuiltinModel<ModelParams, InstanceParams, InstanceData>;
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;
    for(auto model : models()) {
        if (!static_cast<ModelType*>(model)->preAnalysisCore(circuit, s)) {
            return false;
        }
        for(auto instance : model->instances()) {
            if (!static_cast<InstanceType*>(instance)->preAnalysisCore(circuit, s)) {
                return false;
            }
        }
    
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinDevice<ModelParams, InstanceParams, InstanceData>::collapseNodes(
    Circuit& circuit, Status& s
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            if (!static_cast<InstanceType*>(instance)->collapseNodesCore(circuit, s)) {
                return false;
            } 
        }
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinDevice<ModelParams, InstanceParams, InstanceData>::populateStructures(
    Circuit& circuit, Status& s
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            if (!static_cast<InstanceType*>(instance)->populateStructuresCore(circuit, s)) {
                return false;
            }
        }
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinDevice<ModelParams, InstanceParams, InstanceData>::bind(
    Circuit& circuit, 
    CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
    CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
    DelayLines* delayLines, 
    ErrorConsumer& ec
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;
    // Call bind() for all instances
    for(auto model : models()) {
        for(auto instance : model->instances()) {
            if (!static_cast<InstanceType*>(instance)->bindCore(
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

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinDevice<ModelParams, InstanceParams, InstanceData>::evalAndLoad(
    Circuit& circuit, CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, ErrorConsumer& errors, 
    Device::EvalPtr from, Device::EvalPtr to
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;

    // For prevents from falling off the cliff
    auto nMod = models().size();
    for(size_t iMod=from.model; iMod<nMod; iMod++) {
        auto& model = models()[iMod];
        if (model->instanceCount()>0) {
            size_t i1 = (from.model==iMod) ? from.instance : 0;
            size_t i2 = (to.model==iMod) ? (to.instance) : (model->instances().size());
            // For prevents from falling off the cliff
            i2 = std::min(model->instances().size(), i2);
            for(size_t iInst=i1; iInst<i2; iInst++) {
                auto& instance = model->instances()[iInst];
                if (evalSetup && !static_cast<InstanceType*>(instance)->evalCore(circuit, commons, *evalSetup, errors)) {
                    return false;
                }
                if (loadSetup && !static_cast<InstanceType*>(instance)->loadCore(circuit, commons, *loadSetup, errors)) {
                    return false;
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

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
Model* BuiltinDevice<ModelParams, InstanceParams, InstanceData>::createModel(
    Circuit& circuit, Instance* parentInstance, RpnEvaluator& evaluator, const PTModel& parsedModel, Status& s
) {
    using ModelType = BuiltinModel<ModelParams, InstanceParams, InstanceData>;

    auto name = parsedModel.name();

    // If we have a hierarchical parent translate name
    if (parentInstance) {
        name = parentInstance->translate(name);
    }

    // Create model
    auto* model = new ModelType(this, name, parentInstance, parsedModel, s);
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


template<typename ModelParams, typename InstanceParams, typename InstanceData> 
BuiltinModel<ModelParams, InstanceParams, InstanceData>::BuiltinModel(
   DeviceType* device, Id name, Instance* parent, 
   const PTModel& parsedModel, Status& s
) : Model(device, name, parent, parsedModel) {
   Model::setFlags(Model::Flags::IsValid); 
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
std::tuple<bool, bool, bool> BuiltinModel<ModelParams, InstanceParams, InstanceData>::setup(
    Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s
) {
    return setupWrapper(circuit, commons, force, devReq, s);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
std::tuple<bool, bool, bool> BuiltinModel<ModelParams, InstanceParams, InstanceData>::setupWrapper(
    Circuit& circuit, CommonData& commons, bool force, DeviceRequests* devReq, Status& s
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;

    // Do we need to set up all instances? 
    bool forceAllInstances = false;
    bool unknownsChanged = false;
    bool sparsityChanged = false;
    if (force || checkFlags(Flags::NeedsSetup)) {
        auto ok = setupCore(circuit, commons, devReq, s);
        if (!ok) {
            // The problem is big enough to abort simulation
            return std::make_tuple(false, unknownsChanged, sparsityChanged);
        }

        clearFlags(Flags::NeedsSetup);
        
        // After model setup all instances have to be set up
        forceAllInstances = true;
    }
    
    for(auto it : instances()) {
        auto [ok, tmpUnknowns, tmpSparsity] = static_cast<InstanceType*>(it)->setupWrapper(circuit, commons, forceAllInstances, devReq, s);
        unknownsChanged |= tmpUnknowns;
        sparsityChanged |= tmpSparsity;
        if (!ok) {
            return std::make_tuple(false, unknownsChanged, sparsityChanged);
        }
    }

    return std::make_tuple(true, unknownsChanged, sparsityChanged);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
Instance* BuiltinModel<ModelParams, InstanceParams, InstanceData>::createInstance(
    Circuit& circuit, Instance* parentInstance, RpnEvaluator& evaluator, Context* externalContext, const PTInstance& parsedInstance, InstantiationData& idata, Status& s
) {
    using InstanceType = BuiltinInstance<ModelParams, InstanceParams, InstanceData>;
    
    auto name = parsedInstance.name();
    
    // If we have a hierarchical parent translate name
    if (parentInstance) {
        name = parentInstance->translate(name);
    }

    // Create instance
    auto* instance = new InstanceType(this, name, parentInstance, parsedInstance, s);
    if (!instance->checkFlags(Instance::Flags::IsValid)) {
        s.extend(parsedInstance.location());
        delete instance;
        return nullptr;
    }

    // Add to instanceMap of circuit
    if (!circuit.add(instance, s)) {
        delete instance;
        return nullptr;
    }

    // Sanity check (connections should not exceed terminals)
    if (parsedInstance.connections().size()>device()->terminalCount) {
        s.extend(parsedInstance.connections().at(device()->terminalCount).location());
        return nullptr;
    }

    // Bind terminals
    auto& terms = parsedInstance.connections();
    TerminalIndex i=0;
    for(auto it=terms.cbegin(); it!=terms.cend(); ++it, i++) {
        // Translate, if needed
        auto nodeName = it->name();
        nodeName = parentInstance->translateNode(circuit, nodeName);
        auto node = circuit.getNode(nodeName, Node::Flags::PotentialNode, s);
        if (node == nullptr) {
            s.extend(std::string("Failed to obtain node '"+std::string(nodeName)+"' from simulator."));
            s.extend(it->location());
            return nullptr;
        }
        if (!instance->bindNode(i, node, false, s)) {
            s.extend(std::string("Failed to bind terminal ")+std::to_string(i+1)+" of "+std::string(instance->name())+".");
            s.extend(it->location());
            return nullptr;
        }
    }

    // Set instance's parameters, use the evaluator whose latest context is the parent instance's context
    RpnEvaluationNetlistContext ctx(MCData::CtxType::Instance, instance->name());
    auto [ok, changed] = instance->setParameters(
        parsedInstance.parameters(), evaluator, ctx, s,
        circuit.simulatorOptions().core().unknownParameterPolicy()
    );
    if (!ok) {
        return nullptr;
    }

    // Due to setting parameters the ParamsChanged flag is probably set indicating 
    // that parameter propagation is needed. Because we just created the instance 
    // propagation is not needed so clear the flag. 
    instance->clearFlags(Instance::Flags::ParamsChanged);

    // Build all children (models, nodes, instances)
    // Use the evaluator whose latest context is the parent instance's context
    if (!instance->buildHierarchy(circuit, evaluator, idata, s)) {
        return nullptr;
    }

    return instance;
}



template<typename ModelParams, typename InstanceParams, typename InstanceData> 
BuiltinInstance<ModelParams, InstanceParams, InstanceData>::BuiltinInstance(Model* model, Id name, Instance* parent, const PTInstance& parsedInstance, Status &s) 
    : Instance(model, name, parent, parsedInstance), connectedTerminalCount(0) {
    // Create nodes (terminals+internal nodes) list
    // Resize nodes vector
    auto n = static_cast<ModelType*>(model)->device()->nodeIds.size();
    nodes_.resize(n);
    
    // By default all terminals/nodes are unconnected
    for(TerminalIndex i=0; i<n; i++) {
        nodes_[i] = nullptr;
    }

    setFlags(Flags::IsValid);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinInstance<ModelParams, InstanceParams, InstanceData>::bindNode(TerminalIndex n, Node* node, bool dangling, Status& s) {
    if (dangling) {
        // For dangling instance nodes make sure the index is below static node count
        if (n>=staticNodeCount()) {
            s.set(Status::Range, "Attempt to bind to a nonexistent internal node.");
            return false;
        }
    } else {
        // For non-dangling instance nodes, make sure the index is below the number of terminals
        if (n>=terminalCount()) {
            s.set(Status::Range, "Too many connections specified.");
            return false;
        }
    }
    nodes_[n] = node;
    // If the terminal is not a dangling terminal
    // update connected terminal count, assume that there are no unconnected 
    // terminals between two connected terminals
    if (n+1>connectedTerminalCount) {
        connectedTerminalCount = n+1;
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
Node* BuiltinInstance<ModelParams, InstanceParams, InstanceData>::terminal(TerminalIndex n, Status& s) const {
    if (n>=model()->device()->terminalCount) {
        s.set(Status::Range, "Terminal not found.");
        return nullptr;
    }
    return nodes_[n];
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinInstance<ModelParams, InstanceParams, InstanceData>::unbindTerminals(Circuit& circuit, Status& s) {
    for(decltype(connectedTerminalCount) i=0; i<connectedTerminalCount; i++) {
        if (!circuit.releaseNode(nodes_[i], s)) {
            return false;
        }
        nodes_[i] = nullptr;
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinInstance<ModelParams, InstanceParams, InstanceData>::unbindInternalNodes(Circuit& circuit, Status& s) {
    auto n = staticNodeCount();
    for(decltype(n) i=connectedTerminalCount; i<n; i++) {
        if (!circuit.releaseNode(nodes_[i], s)) {
            return false;
        }
        nodes_[i] = nullptr;
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
std::tuple<bool, bool, bool> BuiltinInstance<ModelParams, InstanceParams, InstanceData>::setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s) {
    return setupWrapper(circuit, commons, force, devReq, s);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinInstance<ModelParams, InstanceParams, InstanceData>::setStaticTolerances(Circuit& circuit, CommonData& commons, Status& s) {
    return setStaticTolerancesCore(circuit, commons, s);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
std::tuple<bool, bool, bool> BuiltinInstance<ModelParams, InstanceParams, InstanceData>::setupWrapper(Circuit& circuit, CommonData& commons, bool force, DeviceRequests* devReq, Status& s) {
    auto [ok, unknownsChanged, sparsityChanged] = setupCore(circuit, commons, devReq, s);
    if (ok) {
        clearFlags(Flags::NeedsSetup); 
    }
    return std::make_tuple(ok, unknownsChanged, sparsityChanged);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
void BuiltinInstance<ModelParams, InstanceParams, InstanceData>::jacEntryPtr(double*& destination, EquationIndex e, UnknownIndex u, CSCMatrixAccess* mat, Component comp, const std::optional<MatrixEntryPosition>& mep) {
    destination = mat->valuePtr(MatrixEntryPosition(e, u), comp, mep);
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinInstance<ModelParams, InstanceParams, InstanceData>::createNodesForUnconnectedTerminals(Circuit& circuit, Status& s) {
    for(TerminalIndex i=connectedTerminalCount; i<model()->device()->terminalCount(); i++) {
        // Create/get node
        auto node = getInternalNode(circuit, nodeName(i), Node::Flags::PotentialNode, s);
        if (node==nullptr) {
            return false;
        }
        
        // Bind dangling terminal to node
        if (!bindNode(i, node, true, s)) {
            s.extend(std::string("Failed to bind terminal ")+std::to_string(i+1)+" of "+std::string(name())+" to internal node.");
            s.extend(location());
            return false;
        }
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
bool BuiltinInstance<ModelParams, InstanceParams, InstanceData>::verifyTerminalsConnected(Status& s) {
    // If we require all terminals to be connected, do this
    if (connectedTerminalCount<model()->device()->terminalCount) {
        s.set(Status::Conflicting, "Instance has "+std::to_string(model()->device()->terminalCount)+" terminal(s) but only "+std::to_string(connectedTerminalCount)+" connection(s).");
        return false;
    }
    return true;
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
void BuiltinDevice<ModelParams, InstanceParams, InstanceData>::dump(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    os << pfx << "Builtin device " << name() << "\n";
    auto nNodes = nodeIds.size();
    auto nTerminals = terminalCount;
    os << pfx << "  Static nodes (terminals + static internals = "+std::to_string(nNodes)+", terminals = "+std::to_string(nTerminals)+")\n";
    if (nNodes>0) {
        for(decltype(nNodes) i=0; i<nNodes; i++) {
            os << pfx << "    " << std::string(nodeIds[i]) << "\n";
        }
    }
    auto mpar = Introspection<ModelParams>::count();
    if (mpar>0) {
        os << pfx << "  Model parameters:\n";
        for(ParameterIndex i=0; i<mpar; i++) {
            os << pfx << "    " << std::string(Introspection<ModelParams>::name(i)) << "\n";
        }
    }
    auto ipar = Introspection<InstanceParams>::count();
    if (ipar>0) {
        os << pfx << "  Instance parameters:\n";
        for(ParameterIndex i=0; i<ipar; i++) {
            os << pfx << "    " << std::string(Introspection<InstanceParams>::name(i)) << "\n";
        }
    }
    auto outvars = Introspection<InstanceData>::count();
    if (ipar>0) {
        os << pfx << "  Output variables:\n";
        for(ParameterIndex i=0; i<outvars; i++) {
            os << pfx << "    " << Introspection<InstanceData>::name(i) << "\n";
        }
    }
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
void BuiltinModel<ModelParams, InstanceParams, InstanceData>::dump(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    os << pfx << "Builtin device model " << std::string(name()) << " of device " << device()->name() << "\n";
    if (parameterCount()>0) {
        os << pfx << "  Parameters:\n";
        auto np = parameterCount();
        for(decltype(np) i=0; i<np; i++) {
            Value v;
            getParameter(i, v);
            os << pfx << "    " << std::string(parameterName(i)) << " = " << v << " (" << v.typeName() << ")\n";
        }
    }
}

template<typename ModelParams, typename InstanceParams, typename InstanceData> 
void BuiltinInstance<ModelParams, InstanceParams, InstanceData>::dump(int indent, const Circuit& circuit, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    os << pfx << "Builtin device instance " << std::string(name()) << " of model " << model()->name() << "\n";
    if (terminalCount()>0) {
        os << pfx << "  Terminals: ";
        auto termCount = terminalCount();
        for(decltype(termCount) i=0; i<termCount; i++) {
            os << terminal(i)->name() << " ";
        }
        os << "\n";
    }
    if (parameterCount()>0) {
        os << pfx << "  Parameters:\n";
        auto np = parameterCount();
        for(decltype(np) i=0; i<np; i++) {
            Value v;
            getParameter(i, v);
            os << pfx << "    " << std::string(parameterName(i)) << " = " << v << " (" << v.typeName() << ")\n";
        }
    }
}

}

#endif

