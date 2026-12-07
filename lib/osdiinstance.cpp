#include <cstring>
#include <cstddef>
#include <new>
#include <vector>
#include "osdiinstance.h"
#include "circuit.h"
#include "simulator.h"
#include "libplatform.h"
#include "common.h"


namespace NAMESPACE {

// TODO: check unconnected terminals handling, i.e. BJT with unconnected bulk
//       how are unconnected terminals handled

OsdiInstance::OsdiInstance(OsdiModel* model, Id name, Instance* parentInstance, const PTInstance& parsedInstance, Status &s) 
    : Instance(model, name, parentInstance, parsedInstance), core_(nullptr), connectedTerminalCount(0) {
    core_ = alignedAlloc(sizeof(::max_align_t), model->device()->descriptor()->instance_size);
    // Out of memory: fail loudly rather than memset()-ing a nullptr.
    if (!core_) {
        throw std::bad_alloc();
    }
    memset(core_, 0, model->device()->descriptor()->instance_size);

    // Create nodes (terminals+internal nodes) list
    // Resize nodes vector
    nodes_.resize(staticNodeCount());
    
    // By default all terminals/nodes are unconnected
    auto n = staticNodeCount();
    for(TerminalIndex i=0; i<n; i++) {
        nodes_[i] = nullptr;
    }

    // Internal nodes are created after setup

    // Simulator side state of transition() call sites
    transitions_.resize(model->device()->transitionCount());

    setFlags(Flags::IsValid);
}

OsdiInstance::~OsdiInstance() {
    // Free allocated values (strings and vectors)
    model()->device()->freeValues(model()->core(), core_);
    
    alignedFree(core_);
}

TerminalIndex OsdiInstance::staticNodeCount() const {
    return model()->device()->staticNodeCount();
}

TerminalIndex OsdiInstance::terminalCount() const {
    return model()->device()->terminalCount();
}

std::tuple<TerminalIndex, bool> OsdiInstance::nodeIndex(Id name) const {
    return model()->device()->nodeIndex(name);
}

Id OsdiInstance::nodeName(TerminalIndex ndx) const {
    return model()->device()->nodeName(ndx);
}

bool OsdiInstance::bindNode(TerminalIndex n, Node* node, bool dangling, Status& s) {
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
    if (!dangling && n+1>connectedTerminalCount) {
        connectedTerminalCount = n+1;
    }
    return true;
}

Node* OsdiInstance::terminal(TerminalIndex n, Status& s) const {
    if (n>=terminalCount()) {
        s.set(Status::Range, "Terminal not found.");
        return nullptr;
    }
    return nodes_[n];
}

bool OsdiInstance::unbindTerminals(Circuit& circuit, Status& s) {
    for(decltype(connectedTerminalCount) i=0; i<connectedTerminalCount; i++) {
        if (!circuit.releaseNode(nodes_[i], s)) {
            return false;
        }
        nodes_[i] = nullptr;
    }
    return true;
}

bool OsdiInstance::unbindInternalNodes(Circuit& circuit, Status& s) {
    auto n = staticNodeCount();
    for(decltype(n) i=connectedTerminalCount; i<n; i++) {
        if (!circuit.releaseNode(nodes_[i], s)) {
            return false;
        }
        nodes_[i] = nullptr;
    }
    return true;
}

ParameterIndex OsdiInstance::parameterCount() const {
    return model()->device()->instanceParameterCount();
}

std::tuple<ParameterIndex, bool> OsdiInstance::parameterIndex(Id name) const {
    auto [index, found] = model()->device()->instanceParameterIndex(name);
    if (!found) {
        return std::make_tuple(0, false);
    }
    return std::make_tuple(index, true);
}

Id OsdiInstance::parameterName(ParameterIndex ndx) const {
    if (ndx<parameterCount())
        return model()->device()->instanceParameterName(ndx);
    else
        return Id::none;
}

std::tuple<Value::Type,bool> OsdiInstance::parameterType(ParameterIndex ndx, Status& s) const {
    if (ndx>=model()->device()->instanceParameterCount()) {
        s.set(Status::Range, std::string("Parameter index id=")+std::to_string(ndx)+" out of range.");
        return std::make_tuple(Value::Type::Int, false);
    }
    auto osdiId = model()->device()->instanceOsdiParameterId(ndx);
    return std::make_tuple(model()->device()->parameterType(osdiId), true);
}

bool OsdiInstance::getParameter(ParameterIndex ndx, Value& v, Status& s) const {
    if (ndx>=model()->device()->instanceParameterCount()) {
        s.set(Status::Range, std::string("Parameter index id=")+std::to_string(ndx)+" out of range.");
        return false;
    }
    auto osdiId = model()->device()->instanceOsdiParameterId(ndx);
    return model()->device()->readParameter(osdiId, nullptr, core_, v);
}

std::tuple<bool,bool> OsdiInstance::setParameter(ParameterIndex ndx, const Value& v, Status& s) {
    if (ndx>=model()->device()->instanceParameterCount()) {
        s.set(Status::Range, std::string("Parameter index id=")+std::to_string(ndx)+" out of range.");
        return std::make_tuple(false, false);
    }
    auto osdiId = model()->device()->instanceOsdiParameterId(ndx);
    
    // Write
    auto [ok, changed] = model()->device()->writeParameter(osdiId, model()->core(), core_, v, s);
    
    // Mark instance for parameter propagation
    if (changed) {
        setFlags(Instance::Flags::ParamsChanged);
    }

    return std::make_tuple(ok, changed);
}

std::tuple<bool,bool> OsdiInstance::parameterGiven(ParameterIndex ndx, Status& s) const {
    if (ndx>=model()->device()->instanceParameterCount()) {
        s.set(Status::Range, std::string("Parameter index id=")+std::to_string(ndx)+" out of range.");
        return std::make_tuple(false, false);
    }
    auto osdiId = model()->device()->instanceOsdiParameterId(ndx);
    return model()->device()->parameterGiven(osdiId, nullptr, core_, s);
}

ParameterIndex OsdiInstance::outvarCount() const {
    return model()->device()->outvarCount();
}

std::tuple<ParameterIndex, bool> OsdiInstance::outvarIndex(Id name) const {
    return model()->device()->outvarIndex(name);
}

Id OsdiInstance::outvarName(ParameterIndex ndx) const {
    return model()->device()->outvarName(ndx);
}

std::tuple<Value::Type,bool> OsdiInstance::outvarType(ParameterIndex ndx, Status& s) const {
    if (ndx>=model()->device()->outvarCount()) {
        s.set(Status::Range, std::string("Parameter index id=")+std::to_string(ndx)+" out of range.");
        return std::make_tuple(Value::Type::Int, false);
    }
    auto osdiId = model()->device()->outvarOsdiParameterId(ndx);
    return std::make_tuple(model()->device()->parameterType(osdiId), true);
}

bool OsdiInstance::getOutvar(ParameterIndex ndx, Value& v, Status& s) const {
    if (ndx>=model()->device()->outvarCount()) {
        s.set(Status::Range, std::string("Output variable index id=")+std::to_string(ndx)+" out of range.");
        return false;
    }
    auto osdiId = model()->device()->outvarOsdiParameterId(ndx);
    return model()->device()->readParameter(osdiId, const_cast<void*>(model()->core()), core_, v, s);
}

std::tuple<bool, OutputSource> OsdiInstance::outvarOutputSource(ParameterIndex ndx) const {
    if (ndx>=model()->device()->outvarCount()) {
        return std::make_tuple(false, OutputSource());
    }
    auto [t, ok] = outvarType(ndx);
    if (!ok) {
        return std::make_tuple(false, OutputSource());
    }

    auto osdiId = model()->device()->outvarOsdiParameterId(ndx);
    switch (t) {
        case Value::Type::Int: {
            const int* ptr = model()->device()->parameterPtr<int>(osdiId, model()->core(), core());
            if (ptr) {
                return std::make_tuple(true, OutputSource(ptr));
            }
            break;
        }
        case Value::Type::Real: {
            const double* ptr = model()->device()->parameterPtr<double>(osdiId, model()->core(), core());
            if (ptr) {
                return std::make_tuple(true, OutputSource(ptr));
            }
            break;
        }
        default:
            break;
    }
    return std::make_tuple(false, OutputSource());
}

std::tuple<EquationIndex,EquationIndex> OsdiInstance::sourceExcitation(Circuit& circuit) const {
    if (model()->device()->isSource()) {
        if (model()->device()->isVoltageSource()) {
            // Excitation is the voltage, specified in the flow node equation on RHS
            // +excitation is positive in the sense of residual
            // Branch flow node (+excitation), 0 (-excitation)
            return std::make_tuple(nodes_[2]->unknownIndex(), 0);
        } else {
            // Excitation is the current specified on KCL equations of pos node (with +) and neg node (with -)
            // +excitation is positive in the sense of residual (outflowing currents represent positive residual)
            // Pos node (+excitation), neg node (-excitation)
            return std::make_tuple(nodes_[0]->unknownIndex(), nodes_[1]->unknownIndex());
        }
    }
    return std::make_tuple(0, 0);
}

std::tuple<UnknownIndex,UnknownIndex> OsdiInstance::sourceResponse(Circuit& circuit) const {
    if (model()->device()->isSource()) {
        if (model()->device()->isVoltageSource()) {
            // Response is -flow, obtained as 0 - flow node value
            // 0 (+response), flow node (-response)
            return std::make_tuple(0, nodes_[2]->unknownIndex());
        } else {
            // Response is the voltage between pos node and neg node
            // Pos node (+response), neg node (-response)
            return std::make_tuple(nodes_[0]->unknownIndex(), nodes_[1]->unknownIndex());
        }
    }
    return std::make_tuple(0, 0);
}

std::tuple<EquationIndex, EquationIndex> OsdiInstance::noiseExcitation(Circuit& cir, ParameterIndex ndx) const {
    auto [n1, n2] = model()->device()->noiseExcitation(ndx);
    // If n1, n2 is UINT32_MAX it refers to global ground
    auto e1 = n1==UINT32_MAX ? 0 : nodes_[n1]->unknownIndex();
    auto e2 = n2==UINT32_MAX ? 0 : nodes_[n2]->unknownIndex();
    return std::make_tuple(e1, e2);
}

bool OsdiInstance::loadNoise(Circuit& circuit, double freq, double* noiseDensity) { 
    model()->device()->descriptor()->load_noise(core(), model()->core(), freq, noiseDensity);
    return true;
}

std::tuple<bool, bool, bool> OsdiInstance::setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s) {
    OsdiSimParas sp;
    const auto& opt = circuit.simulatorOptions().core();
    
    // Allocate tables on stack
    double dblArray[OsdiDevice::numSimParas];
    char* chrPtrArray[OsdiDevice::numSimStrParas];
    
    OsdiDevice::populateSimParas(sp, opt, commons, dblArray, chrPtrArray);
    // Verilog-A $temperature is in K, convert the value given by options (in C)
    auto retval = setupWrapper(circuit, sp, opt.temp+273.15, force, forceHiddenState, devReq, s);
    return retval;
}

bool OsdiInstance::setStaticTolerances(Circuit& circuit, CommonData& commons, Status& s) {
    return setStaticTolerancesCore(circuit, commons, s);
}

std::tuple<bool, bool, bool> OsdiInstance::setupWrapper(Circuit& circuit, OsdiSimParas& sp, double temp, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s) {
    auto handle = OsdiCallbackHandle {
        .kind = 1, 
        .name = const_cast<char*>(name().c_str())
    };
    OsdiInitInfo initInfo;

    // Assume unknwons did not change
    bool unknownsChanged = false;

    // If there is no setup history, assume unknowns changed
    if (!checkFlags(Instance::Flags::HasSetupHistory)) {
        unknownsChanged = true;
    }

    if (force || checkFlags(Flags::NeedsSetup)) {
        // setup_instance() API functionm writes only true values to collapsed nodes pattern
        // Therefore we must clear the pattern before calling setup_instance(). 
        // As we go, we store the old patern for comparison. 

        // Can we check for change in unknowns
        bool canCheckUnknownsChange = checkFlags(Instance::Flags::HasSetupHistory);
        
        // If we are not going to check, set cpSize to 1 so that we do not allocate unneccessary space
        OsdiFile::OsdiCollapsedNodesIndex cpSize;
        if (canCheckUnknownsChange) {
            cpSize = collapsedNodesPatternSize();
        } else {
            // We don't want to allocate memory for nothing
            cpSize=1;
        }

        // Get collapsed nodes pattern array
        auto cpat = collapsedNodesPattern();

        // Size comes from the device, so it must live on the heap
        std::vector<bool> cpOldArray(cpSize);

        // Copy pattern to storage so we can check for changes. 
        // Clear it as we go so that setup_instance() can rewrite it
        if (canCheckUnknownsChange) {
            for(decltype(cpSize) i=0; i<cpSize; i++) {
                cpOldArray[i] = cpat[i];
                cpat[i] = false;
            }
        }
        
        // Call setup_instance(), interpret status
        initInfo.flags = (forceHiddenState || checkFlags(Instance::Flags::NeedsInit)) ? INIT_HIDDEN_STATE : 0;
        
        // Random generator seed from va_seed and the hierarchical name (string, not Id index)
        auto seedHash = hash_val(circuit.simulatorOptions().core().va_seed, std::string_view(name().c_str()));
        initInfo.entity_seed = static_cast<uint32_t>(seedHash ^ (seedHash >> 32));
        
        model()->device()->descriptor()->setup_instance(static_cast<void*>(&handle), core(), model()->core(), temp, connectedTerminalCount, &sp, &initInfo);
        auto setupOk = model()->device()->processInitInfo(circuit, initInfo, "Instance", name(), devReq, s);
        if (!setupOk) {
            // The problem is big enough to abort simulation
            // Restore collapsed nodes pattern first
            if (canCheckUnknownsChange) {
                for(decltype(cpSize) i=0; i<cpSize; i++) {
                    cpat[i] = cpOldArray[i];
                }
            }
            return std::make_tuple(false, false, false);
        }

        // Setup succeeded 
        clearFlags(Flags::NeedsSetup);
        clearFlags(Flags::NeedsInit);
        
        // If instance has setup history, compare new node collapse pattern to old pattern. 
        if (canCheckUnknownsChange) {
            // Assume pattern did not change
            unknownsChanged = false;
            for(decltype(cpSize) i=0; i<cpSize; i++) {
                if (cpOldArray[i] != cpat[i]) {
                    // Pattern changed
                    unknownsChanged = true;
                    break;
                }
            }
        }

        // After successful setup instance has setup history
        setFlags(Instance::Flags::HasSetupHistory);
    }

    // OSDI instances cannot change sparsity pattern
    return std::make_tuple(true, unknownsChanged, false);
}

bool OsdiInstance::setStaticTolerancesCore(Circuit& circuit, CommonData& commons, Status& s) {
    // Options
    auto& options = circuit.simulatorOptions().core();
    
    // Are we in spice tolerance mode
    bool spiceMode = options.tolmode==SimulatorOptions::tolmodeSpice;
    
    // Device
    auto dev = model()->device();

    // Get device descriptor
    auto descr = dev->descriptor();

    // Behavioral source data
    auto bd = parsedInstance_.behavioralData();

    // Go through nodes
    for(NodeIndex i=0; i<nodes_.size(); i++) {
        // For behavioral sources, skip the declared controlling-quantity probes
        // (indices 2..terminalCount()-1, i.e. every terminal beyond the two main
        // ones): those nodes are owned and tolerance-tagged by the instance they
        // probe. Internal-only nodes (index >= terminalCount(), e.g. the implicit
        // flow(br) unknown for a voltage-defining behavioral source) are this
        // instance's own and still need to be set below.
        if (bd && i>=2 && i<terminalCount()) {
            continue;
        }
        // Get unknown index
        auto ui = nodes_[i]->unknownIndex();
        if (spiceMode) {
            // Spice mode
            if (descr->nodes[i].is_flow) {
                // Flow node
                updateFlowNodeSpiceTolerances(options, commons, ui);
            } else {
                // Potential node
                updatePotentialNodeSpiceTolerances(options, commons, ui);
            }
        } else {
            // VA mode and mixed mode
            auto [ua, uia, ra, ria] = dev->tolerances(i);
            commons.updateTolerances(ui, ua, uia, ra, ria);
        }
    }
    return true;
}

bool OsdiInstance::propagateParameters(Circuit& circuit, RpnEvaluator& evaluator, Status& s) { 
    if (checkFlags(Flags::ParamsChanged)) {
        clearFlags(Flags::ParamsChanged);
        setFlags(Flags::NeedsSetup);
    }
    return true; 
};
    

bool OsdiInstance::buildHierarchy(Circuit& circuit, RpnEvaluator& evaluator, Status& s) {
    // Create internal nodes
    // Start at the node following the last connected terminal
    // TODO: maybe create internal nodes only for non-terminal nodes
    //       resolve this with BJT and BSIM3SOI models
    auto* descr = model()->device()->descriptor();
    auto n = staticNodeCount();
    for(TerminalIndex i=connectedTerminalCount; i<n; i++) {
        // Do not create internal nodes for terminals of flow nodes that provide control currents
        if (auto bd = parsedInstance_.behavioralData(); bd) {
            if (i>=2+bd->node.size() && i<2+bd->node.size()+bd->flow.size()) {
                continue;
            }
        }
        // Create/get node
        auto node = getInternalNode(
            circuit, nodeName(i), 
            (descr->nodes[i].is_flow ? Node::Flags::FlowNode : Node::Flags::PotentialNode), 
            s
        );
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

bool OsdiInstance::deleteHierarchy(Circuit& circuit, Status& s) {
    // Unbind internal nodes
    return unbindInternalNodes(circuit);
}

bool OsdiInstance::collapseNodesCore(Circuit& circuit, Status& s) {
    auto descr = model()->device()->descriptor();
    auto cpSize = collapsedNodesPatternSize();
    for(decltype(cpSize) i=0; i<cpSize; i++) {
        auto& nodePair = descr->collapsible[i];
        if (collapsedNodesPattern()[i]) {
            if (nodePair.node_2==UINT32_MAX) {
                // Collapse to ground
                if (!circuit.collapseNodes(nodes_[nodePair.node_1], nullptr, s)) {
                    return false;
                }
            } else {
                // Collapse two nodes
                if (!circuit.collapseNodes(nodes_[nodePair.node_1], nodes_[nodePair.node_2], s)) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool OsdiInstance::populateStructuresCore(Circuit& circuit, Status& s) {
    auto* mod = model();
    auto* dev = mod->device();

    // Find controlling current nodes for behavioral sources
    // Bind them to instance terminals, handle node reference count
    if (auto bd = parsedInstance_.behavioralData(); bd) {
        auto nodeIndex = 2 + bd->node.size();
        for(auto& [fId, fVaName, ndx] : bd->flow) {
            auto ctlNode = findControl(circuit, fId, "flow(br)", s);
            if (!ctlNode) {
                return false;
            }
            // Unbind old flow node - decrease reference count
            if (nodes_[nodeIndex] && !circuit.releaseNode(nodes_[nodeIndex], s)) {
                return false;
            }
            // Bind flow node, treat as dangling (do not increase connected terminal count)
            if (!bindNode(nodeIndex, ctlNode, true, s)) {
                return false;
            }
            // Increase reference count because the node was obtained with findNode(), not getNode()
            ctlNode->incRef();
            nodeIndex++;
        }
    }

    // Build Jacobian entries
    auto descr = dev->descriptor();
    auto numEntries = dev->jacobianEntriesCount();
    for(decltype(numEntries) i=0; i<numEntries; i++) {
        auto& entry = dev->jacobianEntry(i);
        auto ne = nodes_[entry.nodes.node_1];
        auto nu = nodes_[entry.nodes.node_2];
        
        EntryFlags f = EntryFlags::NoFlags;
        if (entry.flags & JACOBIAN_ENTRY_RESIST) {
            f = f | EntryFlags::Resistive;
        }
        if (entry.flags & JACOBIAN_ENTRY_REACT) {
            f = f | EntryFlags::Reactive;
        }

        if (auto [_, ok] = circuit.createJacobianEntry(ne, nu, f, s); !ok) {
            return false;
        }
    }

    // Reserve internal states, store indices
    auto internalStateCount = dev->internalStateCount();
    auto stateIndices = stateIndexTable();

    // Allocate entries for internal states
    offsStates = circuit.allocateStates(internalStateCount);
    
    // Set internal state indices (local indices, uint32_t)
    // Because these indices are relative to the chunk allocated for the instance
    // internal state indices start with 0
    for(decltype(internalStateCount) i=0; i<internalStateCount; i++) {
        stateIndices[i] = i;
    }

    // Reserve reactive residual node states
    auto nodeStateCount = dev->nonzeroReactiveResiduals().size()*2;
    circuit.allocateStates(nodeStateCount);
    // Total state vector chunk allocated for the instance 
    // has internalStateCount+nodeStateCount entries

    // Reserve storage for device convergence test
    auto deviceStateCount = descr->num_inputs + 
        // model()->device()->nonzeroResistiveJacobianEntries().size() + 
        // model()->device()->nonzeroReactiveJacobianEntries().size() + 
        dev->nonzeroResistiveResiduals().size() + 
        dev->nonzeroReactiveResiduals().size();
    offsDeviceStates = circuit.allocateDeviceStates(deviceStateCount);

    // Reserve delay history entries
    auto delayCount = dev->absdelayCount();
    offsDelayHistory = circuit.allocateDelayHistory(delayCount);

    // Reserve noise modulation entries
    auto nNoise = dev->noiseSourceCount();
    LocalStorageIndex cnt=0;
    for(decltype(nNoise) i=0; i<nNoise; i++) {
        if (dev->noiseSourceType(i)!=NoiseType::Table) {
            cnt++;
        }
    }
    offsNoiseModulation = circuit.allocateNoiseModulationSlots(cnt);

    // Loop through delays, create (out, in) and (out, out) sparsity pattern entries
    for(decltype(delayCount) i=0; i<delayCount; i++) {
        // y_node is input, z_node is output (same convention as bindCore())
        auto nin = nodes_[descr->absdelays[i].y_node];
        auto nout = nodes_[descr->absdelays[i].z_node];
        // Entries are considered resistive. Complex matrices should be a union of resistive 
        // and reactive entries. At this point real matrices (resistive or reactive) have 
        // the same sparsity pattern (union of both) as complex matrices. 
        if (auto [_, ok] = circuit.createJacobianEntry(nout, nin, EntryFlags::Delay, s); !ok) {
            return false;
        }
        if (auto [_, ok] = circuit.createJacobianEntry(nout, nout, EntryFlags::Delay, s); !ok) {
            return false;
        }
    }

    // Increment residual contribution counters
    auto nodeCount = descr->num_nodes;
    for(decltype(nodeCount) i=0; i<nodeCount; i++) {
        auto nPtr = descr->nodes+i;
        auto node = nodes_[i];
        if (node) {
            if (nPtr->resist_residual_off!=UINT32_MAX) {
                circuit.newResistiveContribution(node);
            }
            if (nPtr->react_residual_off!=UINT32_MAX) {
                circuit.newReactiveContribution(node);
            }
        }
    }

    return true;
}

bool OsdiInstance::bindCore(
    Circuit& circuit, 
    CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
    CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
    DelayLines* delayLines, 
    ErrorConsumer& ec
) {
    auto descr = model()->device()->descriptor();
    // Bind nodes
    auto nodeMapping = nodeMappingArray();
    auto numNodes = model()->device()->staticNodeCount();
    // 1-based unknown index, store it in nodeMapping
    for(decltype(numNodes) i=0; i<numNodes; i++) {
        nodeMapping[i] = nodes_[i]->unknownIndex();
    }

    // Bind Jacobian entries
    if (matResist || matReact) {
        auto numEntries = model()->device()->jacobianEntriesCount();
        auto jacResistArray = resistiveJacobianPointers();
        for(decltype(numEntries) i=0; i<numEntries; i++) {
            // Position contains local terminal/node indices (0-based) 
            auto& entry = model()->device()->jacobianEntry(i);
            
            // Translate them to circuit nodes
            auto ne = nodes_[entry.nodes.node_1];
            auto nu = nodes_[entry.nodes.node_2];
            
            // Translate to equations/unknowns
            auto e = ne->unknownIndex();
            auto u = nu->unknownIndex();
            
            // Set resistive Jacobian element pointer
            if (matResist && !(jacResistArray[i] = matResist->valuePtr(MatrixEntryPosition(e, u), compResist, mepResist))) {
                ec.push(OsdiBindMatrixWrongType{});
                return false;
            }

            // Set reactive Jacobian element pointer
            if (matReact) {
                auto reactivePointer = reactiveJacobianPointer(i);
                if (reactivePointer) {
                    // Set reactive Jacobian pointer
                    if (!(*reactivePointer = matReact->valuePtr(MatrixEntryPosition(e, u), compReact, mepReact))) {
                        ec.push(OsdiBindMatrixWrongType{});
                        return false;
                    }
                }
            }
        }
    }

    // Bind delay lines, binding to matrix elements will be done by analyses. 
    // Analyses are resposible for computing and filling these entries. 
    // Therefore analyses are the ones that actually bind to matrix elements. 
    if (delayLines) {
        auto n = model()->device()->absdelayCount();
        auto atLine = offsDelayHistory;
        for(decltype(n) i=0; i<n; i++, atLine++) {
            // y_node is input, z_node is output
            auto nin = nodes_[descr->absdelays[i].y_node];
            auto nout = nodes_[descr->absdelays[i].z_node];
            if (!delayLines->bindToUnknowns(atLine, nin->unknownIndex(), nout->unknownIndex(), ec)) {
                return false;
            }
        }
    }
    return true;
}

void jacobianWriteSanityCheck(OsdiDescriptor* descriptor, void* model, void* instance, bool resist, bool react) {
    auto nnz = descriptor->num_jacobian_entries;
    auto nnzres = descriptor->num_resistive_jacobian_entries;
    auto nnzreact = descriptor->num_reactive_jacobian_entries;

    // Temporary pointer storage (use vectors instead of VLAs for Clang compatibility)
    std::vector<double*> resPtrs(nnz);
    std::vector<double*> reacPtrs(nnz);

    // Extracted Jacobian contributions via load()
    std::vector<double> resVals(nnz, 0);
    std::vector<double> reacVals(nnz, 0);

    // Extracted Jacobian values via write(), no initialization
    std::vector<double> reswVals(nnzres);
    std::vector<double> reacwVals(nnzreact);

    // Store pointers, redirect to our structures
    auto instResPtrs = getDataPtr<double**>(instance, descriptor->jacobian_ptr_resist_offset);
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        resPtrs[i] = instResPtrs[i];
        instResPtrs[i] = resVals.data()+i;
        if (jac.react_ptr_off != UINT32_MAX) {
            auto reactPtr =  getDataPtr<double**>(instance, jac.react_ptr_off);
            reacPtrs[i] = *reactPtr;
            *reactPtr = reacVals.data()+i;
        } else {
            reacPtrs[i] = nullptr;
        }
    }

    // Get Jacobian contributions
    if (resist) {
        descriptor->load_jacobian_resist(instance, model);
        descriptor->write_jacobian_array_resist(instance, model, reswVals.data());
    }
    if (react) {
        descriptor->load_jacobian_react(instance, model, 1.0);
        descriptor->write_jacobian_array_react(instance, model, reacwVals.data());
    }

    // Check values
    auto resPtr = reswVals.data();
    auto reactPtr = reacwVals.data();
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        if (jac.flags & JACOBIAN_ENTRY_RESIST) {
            // Have resistive entry
            if (resist) {
                if (resVals[i] != *resPtr) {
                    throw std::logic_error("Jacobian mismatch, resistive i="+std::to_string(i));
                }
                resPtr++;
            }
        }
        if (jac.flags & JACOBIAN_ENTRY_REACT) {
            // Have reactive entry
            if (react) {
                if (reacVals[i] != *reactPtr) {
                    throw std::logic_error("Jacobian mismatch, reactive i="+std::to_string(i));
                }
                reactPtr++;
            }
        }
    }

    // Restore pointers
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        instResPtrs[i] = resPtrs[i];
        if (jac.react_ptr_off != UINT32_MAX) {
            auto reactPtr =  getDataPtr<double**>(instance, jac.react_ptr_off);
            *reactPtr = reacPtrs[i];
        }
    }
}

/*
void jacobianLoadWithOffsetSanityCheck(OsdiDescriptor* descriptor, void* model, void* instance, bool resist, bool react) {
    auto nnz = descriptor->num_jacobian_entries;
    
    // Temporary pointer storage
    double* resPtrs[nnz];
    double* reacPtrs[nnz];
    
    // Extracted Jacobian contributions via load() 
    double resVals[nnz] = {0};
    double reacVals[nnz] = {0};

    // Extracted Jacobian values via load_with_offset()
    // 4 slots for each Jacobian entry, initialize to 0
    double reswVals[nnz*4] = {0};
    double reacwVals[nnz*4] = {0};

    // Store pointers, redirect to our resVals, reacVals
    auto instResPtrs = getDataPtr<double**>(instance, descriptor->jacobian_ptr_resist_offset);
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        resPtrs[i] = instResPtrs[i];
        instResPtrs[i] = resVals+i;
        if (jac.react_ptr_off != UINT32_MAX) {
            auto reactPtr =  getDataPtr<double**>(instance, jac.react_ptr_off);
            reacPtrs[i] = *reactPtr;
            *reactPtr = reacVals+i;
        } else {
            reacPtrs[i] = nullptr;
        }
    }

    // Get Jacobian contributions
    if (resist) {
        descriptor->load_jacobian_resist(instance, model);
    }
    if (react) {
        descriptor->load_jacobian_react(instance, model, 1.0);
    }

    // Redirect to reswVals, reacwVals
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        instResPtrs[i] = reswVals+4*i;
        if (jac.react_ptr_off != UINT32_MAX) {
            auto reactPtr =  getDataPtr<double**>(instance, jac.react_ptr_off);
            *reactPtr = reacwVals+4*i;
        }
    }

    // Get Jacobian contributions with offset
    if (resist) {
        // Fill slot 2
        descriptor->load_jacobian_with_offset_resist(instance, model, 2);
    }
    if (react) {
        // Fill slot 1
        descriptor->load_jacobian_with_offset_react(instance, model, 1);
    }

    // Check values
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        // Have resistive entry
        if (resist) {
            if (resVals[i] != reswVals[4*i+2]) {
                throw std::logic_error("Jacobian mismatch, resistive i="+std::to_string(i));
            }
            if (reswVals[4*i]!=0 || reswVals[4*i+1]!=0 || reswVals[4*i+3]!=0) {
                throw std::logic_error("Write outside slot, resistive i="+std::to_string(i));
            }
        }
        // Have reactive entry
        if (react) {
            if (reacVals[i] != reacwVals[4*i+1]) {
                throw std::logic_error("Jacobian mismatch, reactive i="+std::to_string(i));
            }
            if (reacwVals[4*i]!=0 || reacwVals[4*i+2]!=0 || reacwVals[4*i+3]!=0) {
                throw std::logic_error("Write outside slot, reactive i="+std::to_string(i));
            }
        }
    }

    // Restore pointers
    for(decltype(nnz) i=0; i<nnz; i++) {
        auto& jac = descriptor->jacobian_entries[i];
        instResPtrs[i] = resPtrs[i];
        if (jac.react_ptr_off != UINT32_MAX) {
            auto reactPtr =  getDataPtr<double**>(instance, jac.react_ptr_off);
            *reactPtr = reacPtrs[i];
        }
    }
}
*/

bool OsdiInstance::inputBypassCheckCore(Circuit& circuit, CommonData& commons, EvalSetup& evalSetup) {
    // Get descriptor 
    auto model_ = model();
    auto device = model_->device();
    auto descr = device->descriptor();

    // Get options
    auto& options = circuit.simulatorOptions().core();
    auto bypasstol = options.nr_bypasstol;

    // Get stored inputs
    auto input1 = evalSetup.deviceStates+offsDeviceStates;

    // Get inputs table
    auto tab = descr->inputs;
    auto nInputs = descr->num_inputs;
    bool bypass = true;

    // Unknown indices from core (set by bindCore), avoids chasing Node pointers
    auto nodeMapping = nodeMappingArray();

    // We must compare input change between stored input and old_solution.
    // This is the last delta computed by the NR algorithm.
    // because there is no no delta available between two consecutive NR
    // runs we better compute this delta each time anew.
    for(decltype(nInputs) i=0; i<nInputs; i++) {
        // Get column indices within instance
        auto col1 = tab[i].node_1;
        auto col2 = tab[i].node_2;

        // Both nodes are ground, nothing to do
        if (col1==UINT32_MAX && col2==UINT32_MAX) {
            continue;
        }

        // Compute input
        double v1 = 0;
        double abstol = std::numeric_limits<double>::infinity();
        if (col1!=UINT32_MAX) {
            auto u1 = nodeMapping[col1];
            v1 = evalSetup.oldSolution[u1];
            // Update absolute tolerance with unknown abstol of node1
            abstol = std::min(abstol, commons.unknown_abstol[u1]);

        }
        if (col2!=UINT32_MAX) {
            auto u2 = nodeMapping[col2];
            v1 -= evalSetup.oldSolution[u2];
            // Update absolute tolerance with unknown abstol of node2
            abstol = std::min(abstol, commons.unknown_abstol[u2]);
        }
        
        // Get stored input
        auto v0 = input1[i];

        // Get delta
        auto delta = v1-v0;

        // Compute reference value and tolerance
        auto ref = std::abs(v0);
        auto tol = std::max(ref*options.reltol, abstol);

        // Check
        if (std::abs(delta)>tol*bypasstol) {
            // Outside tolerances, no bypass
            bypass = false;
            // Can stop checking 
            break;
        }
    }

    return bypass;
}

bool OsdiInstance::outputBypassCheckCore(Circuit& circuit, CommonData& commons, EvalSetup& evalSetup) {
    // If deviceStates is nullptr, we are done
    if (!evalSetup.deviceStates) {
        return false;
    }

    // If limiting was applied, we are not allowed to bypass. 
    // Clear HasDeviceHistory flag because next time we get here 
    // there will be no history available. 
    if (checkFlags(Flags::LimitingApplied)) {
        // Clear HasDeviceHistory flag, not converged
        clearFlags(Flags::HasDeviceHistory);
        return false;
    }

    // Get descriptor 
    auto model_ = model();
    auto device = model_->device();
    auto descr = device->descriptor();

    // Assume converged if requestHighPrecision==false. 
    // If requestHighPrecision==true, assume not converged. 
    // In the latter case we will only store history 
    // without checking for convergence.
    bool converged = !evalSetup.requestHighPrecision;

    // If no device history is available assume not converged. 
    // Only update history. 
    if (!checkFlags(Flags::HasDeviceHistory)) {
        converged = false;
    }

    // As soon as converged becomes false, convergence checks are skipped, 
    // history is updated regardless of what the value of converged is. 
    
    // Get options
    auto& options = circuit.simulatorOptions().core();
    auto convtol = options.nr_convtol;

    // Nonzero Jacobian indices
    // auto& Jrnz = device->nonzeroResistiveJacobianEntries();
    // Nonzero residual indices
    auto& fnz = device->nonzeroResistiveResiduals();

    // Nonzero Jacobian indices
    // auto& Jcnz = device->nonzeroReactiveJacobianEntries();
    // Nonzero residual indices
    auto& qnz = device->nonzeroReactiveResiduals();

    // Previous input values
    auto input1 = evalSetup.deviceStates+offsDeviceStates;
    
    // Previous values of Jacobian contributions
    // auto Jr1 = input1 + descr->num_inputs;
    // auto Jc1 = Jr1 + Jrnz.size();
    // Previous values of residual contributions
    auto f1 = input1 + descr->num_inputs; // Jr1 + Jrnz.size();
    auto q1 = f1 + fnz.size(); // Jc1 + Jcnz.size();

    // Unknown indices from core (set by bindCore), avoids chasing Node pointers
    auto nodeMapping = nodeMappingArray();

    //
    // Check resistive residual and resistive Jacobian
    // 

    // Allocate arrays with new values (on stack)
    // (Jacobian only because we need to read those from core instance)
    // auto nn = nodes_.size();
    
    // Index of entry in deviceStates subvectors
    size_t i;

    // Loop through resistive residuals, check convergence, write to array of previous values
    // double rres[nn];
    i = 0;
    for(auto resNdx : fnz) {
        // Get unknown index
        auto u = nodeMapping[resNdx];

        // Get new residual
        // If we arrive here limiting was not applied, no need to add linearized residual
        auto resOff = descr->nodes[resNdx].resist_residual_off;
        auto res = *getDataPtr<double*>(core(), resOff);
        // rres[resNdx] = res;
            
        // Skip this if we already know instance is not converged
        // Skip if this residual contributes to ground node
        if (converged && u!=0) {
            // Get absolute tolerance (residual tolerance)
            auto abstol = commons.residual_abstol[u];
            // Compute tolerance
            auto tol = std::max(std::abs(f1[i])*options.reltol, abstol);
            // Compare
            if (std::abs(f1[i]-res) > tol*convtol) {
                // Simulator::dbg() << name() << " : f tol violated @ " << node->name() << 
                //    " " << res << " " << (f1[i]-res) << " " << tol << "\n";
                converged = false;
            }
        }

        // Store in previous values array regardless if tolernce was checked or not
        f1[i] = res;
        
        i++; 
    }

    /*
    // Old solution
    auto x1 = convSetup.oldSolution;

    // Read resistive Jacobian entries
    double Jr2[Jrnz.size()];
    descr->write_jacobian_array_resist(core(), model_->core(), Jr2);
    
    // Loop through resistive Jacobian entries, check convergence, write to array of previous values
    i = 0;
    for(auto jacNdx : Jrnz) {
        // Skip this if we already know instance is not converged
        if (converged) {
            // Get Jacobian entry
            auto& jacEnt = descr->jacobian_entries[jacNdx];

            // Get row and column index within instance
            auto row = jacEnt.nodes.node_1;
            auto col = jacEnt.nodes.node_2;

            auto rowNode = nodes_[row];
            auto colNode = nodes_[col];

            // Get equation number and unknown index
            auto eq = rowNode->unknownIndex();
            auto u = colNode->unknownIndex();

            // Skip check if row or column correspond to ground node
            if (eq!=0 && u!=0) {
                // Get absolute tolerance (resistive residual tolerance of equation)
                auto abstol = commons.residual_abstol[u];

                // Reference value is the residual, we already computed it
                auto res = rres[row];

                // Compute tolerance
                auto tol = std::max(std::abs(res)*options.reltol, abstol);

                // Compare
                if (std::abs((Jr2[i]-Jr1[i])*x1[u])>tol*convtol) {
                    // Simulator::dbg() << name() << " : Jr tol violated @ " << 
                    //    "(" << nodes_[row]->name() << ", " << nodes_[col]->name() << ")\n";
                    converged = false;
                }
            }
        }

        // Store in previous values array
        Jr1[i] = Jr2[i];
        i++; 
    }
    */

    // 
    // Check reactive residual and Jacobian
    //

    // Loop through reactive residuals, check convergence, write to array of previous values
    if (evalSetup.checkReactiveConvergece) {
        // double rreac[nn];

        i = 0;
        for(auto resNdx : qnz) {
            // Get unknown index
            auto u = nodeMapping[resNdx];
            
            // Get new residual
            // If we arrive here limiting was not applied, no need to add linearized residual
            auto resOff = descr->nodes[resNdx].react_residual_off;
            auto res = *getDataPtr<double*>(core(), resOff);
            // rreac[resNdx] = res;

            // Skip this if we already know instance is not converged
            // Skip if this residual contributes to ground node
            if (converged && u!=0) {
                // Get absolute tolerance (idt residual tolerance)
                auto abstol = commons.residual_idt_abstol[u];
                // Compute tolerance
                auto tol = std::max(std::abs(q1[i])*options.reltol, abstol);
                // Compare
                if (std::abs(q1[i]-res) > tol*convtol) {
                    converged = false;
                }
            }

            // Store in previous values array regardless if tolernce was checked or not
            q1[i] = res;
            
            i++;
        }
        
        /*
        // Read reactive Jacobian entries
        double Jc2[Jcnz.size()];
        descr->write_jacobian_array_react(core(), model_->core(), Jc2);
        
        // Loop through resistive Jacobian entries, check convergence, write to array of previous values
        i = 0;
        for(auto jacNdx : Jcnz) {
            // Skip this if we already know instance is not converged
            if (converged) {
                // Get Jacobian entry
                auto& jacEnt = descr->jacobian_entries[jacNdx];

                // Get row and column index within instance
                auto row = jacEnt.nodes.node_1;
                auto col = jacEnt.nodes.node_2;

                auto rowNode = nodes_[row];
                auto colNode = nodes_[col];

                // Get equation number and unknown index
                auto eq = rowNode->unknownIndex();
                auto u = colNode->unknownIndex();
                
                // Skip check if row or column correspond to ground node
                if (eq!=0 && u!=0) {
                    // Get absolute tolerance (resistive residual idt tolerance of equation)
                    auto abstol = commons.residual_idt_abstol[u]; 

                    // Reference value is the residual, we already computed it
                    auto res = rreac[row];

                    // Compute tolerance
                    auto tol = std::max(std::abs(res)*options.reltol, abstol);

                    // Compare
                    if (std::abs((Jc2[i]-Jc1[i])*x1[u])>tol*convtol) {
                        converged = false;
                    }
                }
            }

            // Store in previous values array
            Jc1[i] = Jc2[i];
            i++;
        }
        */
    }

    //
    // Compute input values from old_solution, but only if outputs are converged. 
    // We need input history only if we are going to check the input change for 
    // convergence. 
    if (converged) {
        auto tab = descr->inputs;
        auto nInputs = descr->num_inputs;
        for(decltype(nInputs) i=0; i<nInputs; i++) {
            // Get column indices within instance
            auto col1 = tab[i].node_1;
            auto col2 = tab[i].node_2;

            // Compute input value
            double vin = 0;
            if (col1!=UINT32_MAX) {
                auto u1 = nodeMapping[col1];
                vin = evalSetup.oldSolution[u1];
            }
            if (col2!=UINT32_MAX) {
                auto u2 = nodeMapping[col2];
                vin -= evalSetup.oldSolution[u2];
            }
            
            // Store input value
            input1[i] = vin;
        }
    }

    // Count converged instances
    evalSetup.threadData().instancesConvergenceChecks++;
    if (converged) {
        evalSetup.threadData().convergedInstances++; 
    }

    // Device has (output) history now
    // Input history is updated only if outputs are converged. 
    setFlags(Flags::HasDeviceHistory);

    return converged;
}

void OsdiInstance::acceptTransitions(const OsdiTransition* tr, double time, double dt, double defaultRamp, double tolFact, bool debug) {
    // Called after the model's accept()
    // Step limiting and discontinuities are handled by evalCore()
    for(size_t i=0; i<transitions_.size(); i++) {
        auto& ts = transitions_[i];
        auto inputAccepted = *getDataPtr<double*>(core(), tr[i].input_accepted_offset);
        if (dt==0) {
            // OP, DC, tran at t=0, clear queue, flat ramp at accepted input
            ts.reset(inputAccepted, time);
            continue;
        }
        auto res = tolFact*timeRelativeTolerance*time;
        // Sanity check, e.tstart<time means a missed breakpoint,
        // the transition is still applied at e.tstart
        if (debug && !ts.empty() && ts.first().tstart<time-res) {
            Simulator::dbg() << "Instance '" << name() << "', transition " << i
                << ": missed breakpoint at t=" << ts.first().tstart << ", applied at t=" << time << ".\n";
        }
        // New posted transition (tbegin<0 if none)
        OsdiTransitionEvent ex {
            .tstart = *getDataPtr<double*>(core(), tr[i].tbegin_offset),
            .tr = *getDataPtr<double*>(core(), tr[i].tr_offset),
            .tf = *getDataPtr<double*>(core(), tr[i].tf_offset),
            .vend = inputAccepted
        };
        ts.procQueue(ex, ts.ramp, time, res, defaultRamp, true);
    }
}

bool OsdiInstance::evalCore(Circuit& circuit, CommonData& commons, OsdiSimInfo& simInfo, EvalSetup& evalSetup, ErrorConsumer& errors) {
    // Get descriptor 
    auto model_ = model();
    auto device = model_->device();
    auto descr = device->descriptor();

    // Prepare callback handle
    OsdiCallbackHandle handle = OsdiCallbackHandle {
        .kind = 3, 
        .name = const_cast<char*>(name().c_str())
    };

    // Update simInfo - for now no need to do this because 
    // evalSetup->initializeLimiting does not change 
    // during OsdiDevice::evalAndLoad(). 
    // updateSimInfo() only updates the OsdiSimParas entry
    // that is read when the model requests $simparam("iniLim"). 
    // and is based on evalSetup->initializeLimiting. 
    // OsdiSimParas entry was already set in populateSimParas() which 
    // is called at the beginning of OsdiDevice::evalAndLoad(). 
    // OsdiDevice::updateSimInfo(simInfo, evalSetup);

    // Set beginning of state vector chunk belonging to this instance
    simInfo.prev_state = evalSetup.oldStates + offsStates;
    simInfo.next_state = evalSetup.newStates + offsStates;

    // Get bound step offset
    auto bsOffs = descr->bound_step_offset;

    // Get discontinuity offset
    auto discOffs = device->discontinuityOffset();

    // TODO: when timestep is very small elements are bypassed when they should not be bypassed. 
    //       This is probably because changes between two consecutive timepoints are 
    //       small and are mistakenly identified as small enough for instance convergence. 
    //       A similar problem happens in inputBypassCheckCore(), but this time with 
    //       the components of the circuit's solution. 
    //       Must do something about this. 
    //       This bug does not affect nr_acctbypass and sweep_innerbypass where the 
    //       change between two consecutive circuit solutions is 0. 
    
    // Inactive element bypass
    bool nr_bypass = circuit.simulatorOptions().core().nr_bypass;

    // Check if device is bypassable and high precision is not requested
    bool bypass = false;
    evalSetup.threadData().bypassableInstances++;

    if (!device->checkFlags(Device::Flags::Bypassable)) {
        // Not bypassable, nothing to do
    } else if (evalSetup.requestHighPrecision) {
        // If high precision is required, bypass is out of question
        bypass = false;
        // If device output is converged, this is a bypass opportunity that was not taken
        if (checkFlags(Flags::OutputConverged)) {
            evalSetup.threadData().bypassOpportunuties++;
        }
        // Not bypassed, output no longer converged
        clearFlags(Flags::Bypassed|Flags::OutputConverged);
    } else if (evalSetup.forceBypass) {
        // Forcing a bypass (continuation bypass)
        bypass = true;
        // This is a bypass opportunity that was taken
        evalSetup.threadData().bypassOpportunuties++;
        // Bypass regardless of converged flag, do not change converged flag
        setFlags(Flags::Bypassed);
    } else if (evalSetup.allowBypass) {
        // Bypass is allowed (inactive element bypass)
        if (checkFlags(Flags::OutputConverged)) {
            // Device output is converged, this is a bypass opportunity
            evalSetup.threadData().bypassOpportunuties++;
            // Converged, check if we can bypass
            if (inputBypassCheckCore(circuit, commons, evalSetup)) {
                // Bypassing
                bypass = true;
                setFlags(Flags::Bypassed);
            } else {
                // Not bypassing, leave converged mode
                bypass = false;
                clearFlags(Flags::Bypassed|Flags::OutputConverged);
            }
        } else {
            // Output not converged, not bypassing 
            bypass = false;
            // This is not a bypass opportunity
            // Clear Bypassed flag
            clearFlags(Flags::Bypassed);
        }
    } else {
        // Bypass not allowed, clear output converged flag
        bypass = false;
        clearFlags(Flags::Bypassed|Flags::OutputConverged);
    }

    // Evaluation, skip it if bypass is true
    if (bypass) {
        evalSetup.threadData().bypassedInstances++;
        // The reactive residuals will be stored in the states even if instance is bypassed. 
        // The stored value will be taken from the last instance evaluation. 
        // But we must make sure we copy the states of the limiting functions to new states.  
        // These values are normally written by the device evaluation function which we now bypass. 
        auto isCount = device->internalStateCount();
        if (isCount>0) {
            auto nodeStateIndex = offsStates;
            for(decltype(isCount) i=0; i<isCount; i++) {
                evalSetup.newStates[nodeStateIndex] = evalSetup.oldStates[nodeStateIndex];
                nodeStateIndex++;
            }
        }
    } else {
        // Transition outputs follow the ramps
        if (simInfo.dt>0) {
            auto tr = device->transitions();
            for(size_t i=0; i<transitions_.size(); i++) {
                *getDataPtr<double*>(core(), tr[i].output_offset) = transitions_[i].ramp.value(simInfo.abstime);
            }
        }

        // Core evaluation, need to call it always to compute bound step
        auto evalFlags = descr->eval(&handle, core(), model_->core(), &simInfo);

        // Transition discontinuities and next breakpoint
        if (simInfo.dt>0 && transitions_.size()>0) {
            auto tr = device->transitions();
            auto defaultRamp = circuit.simulatorOptions().core().tran_dflramp;
            auto t = simInfo.abstime;
            auto res = circuit.simulatorOptions().core().tran_tstimetol*timeRelativeTolerance*t;
            for(size_t i=0; i<transitions_.size(); i++) {
                auto& ts = transitions_[i];
                auto inputPending = *getDataPtr<double*>(core(), tr[i].input_pending_offset);
                auto inputAccepted = *getDataPtr<double*>(core(), tr[i].input_accepted_offset);
                auto tbegin = *getDataPtr<double*>(core(), tr[i].tbegin_offset);
                bool posted = inputPending!=inputAccepted;

                // Pending transition starts now (td=0)
                if (posted && tbegin<=t+res) {
                    evalSetup.setDiscontinuity(1);
                }
                // Running transition starts/ends now
                if (std::abs(t-ts.ramp.tstart)<=res || (ts.ramp.breakAtEnd && std::abs(t-ts.ramp.tend)<=res)) {
                    evalSetup.setDiscontinuity(1);
                }
                // Queued transition starts now
                for(auto k=static_cast<HistoryDepthIndexDelta>(ts.queue.valueCount())-1; k>=0; k--) {
                    auto tq = ts.queue.at(k).tstart;
                    if (tq>t+res) {
                        break;
                    }
                    if (std::abs(t-tq)<=res) {
                        evalSetup.setDiscontinuity(1);
                    }
                }

                if (!evalSetup.computeNextBreakpoint) {
                    continue;
                }

                // Ramp after accept(), queue is not changed
                auto tx = posted ? tbegin : -1.0;
                OsdiTransitionEvent ex {
                    .tstart = tx,
                    .tr = *getDataPtr<double*>(core(), tr[i].tr_offset),
                    .tf = *getDataPtr<double*>(core(), tr[i].tf_offset),
                    .vend = inputPending
                };
                auto tmpRamp = ts.ramp;
                ts.procQueue(ex, tmpRamp, t, res, defaultRamp, false);

                // Next breakpoint, queued entries at or after tx are deleted by accept()
                auto nextBreak = std::numeric_limits<double>::infinity();
                if (tx>t+res) {
                    nextBreak = tx;
                }
                if (tmpRamp.breakAtEnd && tmpRamp.tend>t+res) {
                    nextBreak = std::min(nextBreak, tmpRamp.tend);
                }
                auto tq = ts.nextStart(t+res);
                if (tx<0 || tq<tx) {
                    nextBreak = std::min(nextBreak, tq);
                }
                if (nextBreak<std::numeric_limits<double>::infinity()) {
                    evalSetup.setBreakPoint(nextBreak, commons);
                }
            }
        }

        // Handle evalFlags
        if (evalFlags & EVAL_RET_FLAG_LIM) {
            // If some variable x is linearized to xl the Jacobian is computed at xl instead of x
            // i.e. limiting takes place and EVAL_RET_FLAG_LIM is set
            // We are may not stop the NR loop until this flag is gone for all instances. 
            // evalSetup limiting flag is sticky (ORed across instances)
            evalSetup.threadData().limitingApplied = true;
            // Per-instance flag, set it now
            setFlags(Flags::LimitingApplied);
        } else {
            // Per-instance flag, clear it now
            clearFlags(Flags::LimitingApplied);
        }

        if (evalFlags & EVAL_RET_FLAG_FATAL) [[unlikely]] {
            // Fatal error occurred, must abort simulation. 
            evalSetup.threadData().requests.abort = true;
        } 
        if (evalFlags & EVAL_RET_FLAG_FINISH) [[unlikely]] {
            // $finish was called asking the simulator to finish simulation 
            // (exit gracefully) if the current iteration converged. 
            evalSetup.threadData().requests.finish = true;
        } 
        if (evalFlags & EVAL_RET_FLAG_STOP) [[unlikely]] {
            // $stop was called asking the simulator to pause the simulation
            // if the current iteration converged. 
            evalSetup.threadData().requests.stop = true;
        }
    }
    
    auto nodeStateIndex = offsStates + device->internalStateCount();
    if (evalSetup.integCoeffs || evalSetup.storeReactiveState) {
        // Unknown indices from core (set by bindCore), avoids chasing Node pointers
        auto nodeMapping = nodeMappingArray();
        for(auto i : device->nonzeroReactiveResiduals()) {
            // Get unknown index
            auto u = nodeMapping[i];
            // For ground nodes, skip the rest
            if (u!=0) {
                // Get residual offset and residual
                auto resOff = descr->nodes[i].react_residual_off;
                auto contrib = *getDataPtr<double*>(core(), resOff);
                // Add linearized residual 
                // (note that the negative of the linearized residual is stored)
                if (checkFlags(Flags::LimitingApplied)) {
                    auto offsLim = descr->nodes[i].react_limit_rhs_off;
                    if (offsLim!=UINT32_MAX) {
                        contrib -= *getDataPtr<double*>(core(), offsLim);
                    }
                }
                // Store reactive residual contribution in states vector
                evalSetup.newStates[nodeStateIndex] = contrib;
                // Differentiate if requested
                if (evalSetup.integCoeffs) {
                    double flow = evalSetup.integCoeffs->differentiate(contrib, nodeStateIndex);
                    // Store in states vector
                    evalSetup.newStates[nodeStateIndex+1] = flow;
                }
            }
            // Go to next node (skip two state vector entries - charge and flow)
            nodeStateIndex += 2;
        }
    }

    /*
    // Residual debugging
    Simulator::dbg() << "  Instance " << name() << "\n";
    for(uint32_t i=0; i<descr->num_nodes; i++) {
        auto resOff = descr->nodes[i].resist_residual_off;
        auto resLimOff = descr->nodes[i].resist_limit_rhs_off;
        auto reactOff = descr->nodes[i].react_residual_off;
        auto reactLimOff = descr->nodes[i].react_limit_rhs_off;
        
        Simulator::dbg() << "    " << i << " " << descr->nodes[i].name << ": offsets " << "res " << resOff << " reslim " << resLimOff;
        Simulator::dbg() << " react " << reactOff << " reactlim " << reactLimOff << " : ";
        Simulator::dbg()  << "resistive=";
        if (resOff!=UINT32_MAX) {
            Simulator::dbg()  << *getDataPtr<double*>(core(), resOff);
        }
        if (resLimOff!=UINT32_MAX) {
            Simulator::dbg()  << " - " << *getDataPtr<double*>(core(), resLimOff);
        }
        Simulator::dbg()  << ", reactive=";
        if (reactOff!=UINT32_MAX) {
            Simulator::dbg()  << *getDataPtr<double*>(core(), reactOff);
        }
        if (reactLimOff!=UINT32_MAX) {
            Simulator::dbg()  << " - " << *getDataPtr<double*>(core(), reactLimOff);
        }
        Simulator::dbg() << "\n"; 
    }
    */
    
    if (evalSetup.computeBoundStep) {
        if (bsOffs!=UINT32_MAX) {
            evalSetup.setBoundStep(*getDataPtr<double*>(core(), bsOffs));
        }
    }

    // Discontinuity, slot is -1 if none was signalled (device is not bypassable)
    if (discOffs!=UINT32_MAX) {
        evalSetup.setDiscontinuity(*getDataPtr<int32_t*>(core(), discOffs));
    }

    // Convergence check of residuals, update history. 
    // The following must hold to do this:
    // - nr_bypass enabled
    // - device is bypassable
    // - device is not bypassed
    //   - evalSetup.forceBypass is disabled and
    //   - device is not bypassed due to inactive element bypass (Flag::Bypassed)
    if (nr_bypass && device->checkFlags(Device::Flags::Bypassable) && !evalSetup.forceBypass && !checkFlags(Flags::Bypassed)) {
        auto converged = outputBypassCheckCore(circuit, commons, evalSetup);
        if (converged) {
            // Mark outputs as converged
            setFlags(Flags::OutputConverged);
        } else {
            // Mark outputs as not converged
            clearFlags(Flags::OutputConverged);
        }
    }

    return true;
}

bool OsdiInstance::loadCore(Circuit& circuit, CommonData& commons, LoadSetup& loadSetup, ErrorConsumer& errors) {
    // Get descriptor
    auto model_ = model();
    auto device = model_->device();
    auto descr = device->descriptor();

    Accounting::Timepoint td0;
    if constexpr(devacct) {
        td0 = Accounting::wclk();
    }

    /*
    // For development
    jacobianWriteSanityCheck(
        model()->device()->descriptor(), model()->core(), core(), 
        loadSetup.loadResistiveJacobian || loadSetup.loadTransientJacobian, 
        loadSetup.loadReactiveJacobian || loadSetup.loadTransientJacobian
    );
    */

    /*
    // For development
    jacobianLoadWithOffsetSanityCheck(
        model()->device()->descriptor(), model()->core(), core(), 
        loadSetup.loadResistiveJacobian || loadSetup.loadTransientJacobian, 
        loadSetup.loadReactiveJacobian || loadSetup.loadTransientJacobian
    );
    */
    
    // Loading
    
    // Load Jacobian computed with limiting (if it was computed)
    if (loadSetup.loadResistiveJacobian) {
        if (loadSetup.jacobianLoadOffset==0) {
            descr->load_jacobian_resist(core(), model_->core());
        } else {
            descr->load_jacobian_with_offset_resist(core(), model_->core(), loadSetup.jacobianLoadOffset);
        }
    }
    if (loadSetup.loadReactiveJacobian) {
        if (loadSetup.jacobianLoadOffset==0) {
            descr->load_jacobian_react(core(), model_->core(), loadSetup.reactiveJacobianFactor);
        } else {
            descr->load_jacobian_with_offset_react(core(), model_->core(), loadSetup.jacobianLoadOffset); 
        }
    }
    if (loadSetup.loadTransientJacobian) {
        if (loadSetup.jacobianLoadOffset==0) {
            descr->load_jacobian_tran(core(), model_->core(), loadSetup.integCoeffs->leadingCoeff());
        } else {
            // Not supported, needs support in OpenVAF
            // At this point it is not needed. 
            errors.push(OsdiUnsupportedTranJacOffs(name()));
            return false;
        }
    }

    // Without limiting the residual is 
    //   g(x)
    // With limiting it is linearized above xl so it is actually
    //   g(xl) + Jg(xl) (x-xl)
    // g(xl) part is loaded by 
    //   load_residual_resist()
    // Jg(xl) (xl-x) = -Jg(xl) (x-xl) is the linearized rhs residual part and is loaded by 
    //   load_lim_rhs_resist()
    // The second one needs to be subtracted from the first one to get the 
    // actual residual, i.e.
    //   actual_residual_when_limiting = residual - linearized_rhs_residual
    // To maintain cache locality load_residual_*() and load_lim_rhs_*() must be 
    // called close together for the same instance. 
    
    // Load residual
    if (loadSetup.resistiveResidual) {
        descr->load_residual_resist(core(), model_->core(), loadSetup.resistiveResidual);
    }
    if (loadSetup.reactiveResidual) {
        descr->load_residual_react(core(), model_->core(), loadSetup.reactiveResidual);
    }

    // Load limited residual only if limiting was applied
    if (checkFlags(Flags::LimitingApplied)) {
        if (loadSetup.linearizedResistiveRhsResidual) {
            descr->load_limit_rhs_resist(core(), model_->core(), loadSetup.linearizedResistiveRhsResidual);
        }
        if (loadSetup.linearizedReactiveRhsResidual) {
            descr->load_limit_rhs_react(core(), model_->core(), loadSetup.linearizedReactiveRhsResidual); 
        }
    }

    // Unknown indices from core (set by bindCore), avoids chasing Node pointers
    auto nodeMapping = nodeMappingArray();

    // Update maximal resistive residual contribution
    if (loadSetup.maxResistiveResidualContribution) {
        for(auto i : model()->device()->nonzeroResistiveResiduals()) {
        // for(uint32_t i=0; i<descr->num_nodes; i++) {
            // Get unknown index
            auto u = nodeMapping[i];
            // For ground nodes, skip the rest
            if (u!=0) {
                // Get residual offset and residual
                auto offs = descr->nodes[i].resist_residual_off;
                double contrib = *getDataPtr<double*>(core(), offs);
                // Add linearized residual
                // (note that the negative of the linearized residual is stored)
                if (checkFlags(Flags::LimitingApplied)) {
                    auto offsLim = descr->nodes[i].resist_limit_rhs_off;
                    if (offsLim!=UINT32_MAX) {
                        contrib -= *getDataPtr<double*>(core(), offsLim);
                    }
                }
                // Update
                contrib = std::abs(contrib);
                if (contrib > loadSetup.maxResistiveResidualContribution[u]) {
                    loadSetup.maxResistiveResidualContribution[u] = contrib;
                }
            }
        }
    }
    
    // Update maximal reactive residual contribution and its derivative
    auto nodeStateIndex = offsStates + device->internalStateCount();
    if (
        loadSetup.reactiveResidualDerivative || 
        loadSetup.maxReactiveResidualContribution || 
        loadSetup.maxReactiveResidualDerivativeContribution
    ) {
        for(auto i : device->nonzeroReactiveResiduals()) {
            // Get unknown index
            auto u = nodeMapping[i];
            // For ground nodes, skip the rest
            if (u!=0) {
                // No need to compute it, retrieve it from states
                // Also retrieve derivative wrt time
                auto contrib = loadSetup.newStates[nodeStateIndex];
                auto flow = loadSetup.newStates[nodeStateIndex+1];
                // Store in rhs
                if (loadSetup.reactiveResidualDerivative) {
                    loadSetup.reactiveResidualDerivative[u] += flow;
                }
                // Update max
                if (loadSetup.maxReactiveResidualContribution) {
                    contrib = std::abs(contrib);
                    if (contrib > loadSetup.maxReactiveResidualContribution[u]) {
                        loadSetup.maxReactiveResidualContribution[u] = contrib;
                    }
                }
                if (loadSetup.maxReactiveResidualDerivativeContribution) {
                    flow = std::abs(flow);
                    if (flow > loadSetup.maxReactiveResidualDerivativeContribution[u]) {
                        loadSetup.maxReactiveResidualDerivativeContribution[u] = flow;
                    }
                }
            }
            // Go to next node
            nodeStateIndex += 2;
        }
    }

    // Load delay line delays and maxdelays
    if (loadSetup.delayLines_) {
        // Go through all delays
        auto n = model()->device()->absdelayCount();
        for(decltype(n) i=0; i<n; i++) {
            // Compute global index
            GlobalStorageIndex delayNdx = offsDelayHistory + i;
            // delay
            auto offs = descr->absdelays[i].td_offset;
            auto td = *getDataPtr<double*>(core(), offs);
            // max delay
            auto maxDelayOffs = descr->absdelays[i].maxdelay_offset;
            if (maxDelayOffs!=UINT32_MAX) {
                // Variable delay
                auto maxDelay = *getDataPtr<double*>(core(), maxDelayOffs);
                // If this is the first timepoint store maxdelay
                if (loadSetup.firstTimepoint) {
                    loadSetup.delayLines_->setMaxDelay(delayNdx, maxDelay);
                }
                // Store delay always
                if (!loadSetup.delayLines_->setDelay(delayNdx, td)) {
                    errors.push(OsdiDelayChangeDetected(name()));
                    return false;
                }
            } else {
                // No maxdelay, delay is determined at first timepoint
                if (loadSetup.firstTimepoint) {
                    if (!loadSetup.delayLines_->setDelay(delayNdx, td)) {
                        errors.push(OsdiDelayChangeDetected(name()));
                        return false;
                    }
                    loadSetup.delayLines_->setMaxDelay(delayNdx, td);
                }
            }
        }
    }

    // Noise modulation functions, exponent change check
    if (loadSetup.noiseSourceStride) {
        auto atSrc = offsNoiseModulation;
        auto nNoise = model()->device()->noiseSourceCount();
        loadSetup.noiseDensityScratchpad.resize(nNoise);
        loadSetup.noiseExponentScratchpad.resize(nNoise);
        loadNoiseParameters(
            circuit, 
            loadSetup.noiseDensityScratchpad.data(), 
            loadSetup.noiseExponentScratchpad.data()
        );
        // Our noise is m(t)n(t) where m(t) is the modulation function 
        // and n(t) is the stationary noise. The one-sided PSD at t is
        //   sign(m(t)) |m(t)|^2 A/f^alpha 
        // Absorb A into ma(t)
        //   sign(ma(t)) |ma(t)|^2 / f^alpha 
        // If modulation function is ma(t) the PSD of stationary noise is 
        //   1/f^alpha
        // (for white noise alpha=0, for flicker noise 0<alpha<2). 
        // Because OSDI returns the one-sided PSD the value we get as 
        // noiseDensity (D) is 
        //   D = 2 sign(ma(t)) |ma(t)|^2
        // The corresponding modulation function ma(t) is then
        // ma(t) = sign(D) sqrt(|D|/2)
        for(decltype(nNoise) i=0; i<nNoise; i++) {
            auto at = loadSetup.noiseSourceStride*atSrc + loadSetup.jacobianLoadOffset;
            auto D = loadSetup.noiseDensityScratchpad[i];
            auto m = (D>=0?1:-1)*std::sqrt(std::abs(D)/2);
            switch (model()->device()->noiseSourceType(i)) {
                case NoiseType::White:
                    (*loadSetup.noiseModulationFunction)[at] = m;
                    (*loadSetup.noiseExponent)[atSrc] = 0.0;
                    atSrc++;
                    break;
                case NoiseType::Flicker: {
                    (*loadSetup.noiseModulationFunction)[at] = m;
                    auto newExp = loadSetup.noiseExponentScratchpad[i];
                    // Check exponent for all but the first point (initialization)
                    if (loadSetup.jacobianLoadOffset>0) {
                        if ((*loadSetup.noiseExponent)[atSrc]!=newExp) {
                            errors.push(OsdiNoiseExponentChangeDetected(name(), noiseSourceName(i)));
                            return false;
                        }
                    }
                    (*loadSetup.noiseExponent)[atSrc] = newExp;
                    atSrc++;
                    break;
                }
                case NoiseType::Table:
                    // Table sources have no modulation function; no slot was
                    // reserved for them above.
                    break;
            }
        }
    }

    return true;
}

void OsdiInstance::dump(int indent, const Circuit& circuit, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    os << pfx << "Osdi device instance " << std::string(name()) << " of model " << model()->name() << "\n";
    if (terminalCount()>0) {
        os << pfx << "  Terminals: ";
        auto termCount = terminalCount();
        for(decltype(termCount) i=0; i<termCount; i++) {
            os << terminal(i)->name() << " ";
        }
        os << "\n";
    }
    auto desc = model()->device()->descriptor();
    if (desc->num_collapsible>0) {
        auto pattern = collapsedNodesPattern();
        auto n = collapsedNodesPatternSize();
        bool have = false;
        for(decltype(n) i=0; i<n; i++) {
            if (pattern[i]) {
                have = true;
                break;
            }
        }
        if (have) {
            os << pfx << "  Collapsed node pairs:\n";
            for(ParameterIndex i=0; i<desc->num_collapsible; i++) {
                if  (!pattern[i]) {
                    continue;
                }
                auto n1 = desc->collapsible[i].node_1;
                auto n2 = desc->collapsible[i].node_2;
                os << pfx << "    " << desc->nodes[n1].name;
                if (n2!=UINT32_MAX) {
                    os << ", " << desc->nodes[n2].name;
                } else {
                    os << ", (ground)";
                }
                os << "\n";
            }
        }
    }
    if (parameterCount()>0) {
        os << pfx << "  Parameters:\n";
        auto np = parameterCount();
        for(decltype(np) i=0; i<np; i++) {
            Value v;
            getParameter(i, v);
            auto [ok, given] = parameterGiven(i);
            os << pfx << "    " << std::string(parameterName(i)) << " = " << v << " (" << v.typeName() << ")";
            if (!given) {
                os << " (not given)";
            }
            os << "\n";
        }
    }
    // Output variables (opvars) - computed values from instance setup
    if (outvarCount()>0) {
        os << pfx << "  Output variables:\n";
        auto nop = outvarCount();
        for(decltype(nop) i=0; i<nop; i++) {
            Value v;
            Status s;
            if (getOutvar(i, v, s)) {
                os << pfx << "    " << std::string(outvarName(i)) << " = " << v << " (" << v.typeName() << ")\n";
            }
        }
    }
}

}
