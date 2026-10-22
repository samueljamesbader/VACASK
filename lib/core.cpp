#include "core.h"
#include "common.h"

namespace NAMESPACE {

AnalysisCore::AnalysisCore(OutputDescriptorResolver& parentResolver, Circuit& circuit, CommonData& commons) 
    : parentResolver(parentResolver), circuit(circuit), commons(commons), savesCount(0), initialStep(false), finalStep(false) {
}

size_t AnalysisCore::stateStorageSize() const { 
    return coreStates.size(); 
}

size_t AnalysisCore::allocateStateStorage(size_t n) { 
    auto nOld = coreStates.size();
    coreStates.resize(nOld+n); 
    
    // Initially no state is coherent nor valid
    for(decltype(nOld) i=nOld; i<nOld+n; i++) {
        coreStates[i].coherent = false;
        coreStates[i].valid = false;
    }
    
    return nOld;
};

void AnalysisCore::deallocateStateStorage(size_t n) { 
    auto nOld = coreStates.size();
    if (n==0 || n>nOld) {
        n = nOld;
    }
    coreStates.resize(nOld-n);
}

void AnalysisCore::makeStateIncoherent(size_t ndx) { 
    coreStates.at(ndx).coherent = false;
}

void AnalysisCore::clearOutputDescriptors() {
    outputDescriptors.clear();
    outputDescriptorIndices.clear();
    savesCount = 0;
}

bool AnalysisCore::addOutputDescriptor(const OutputDescriptor& descr) {
    // Avoids duplicates
    auto [it, inserted] = outputDescriptorIndices.insert({descr.name, outputDescriptors.size()});
    if (inserted) {
        outputDescriptors.push_back(descr);
    }
    return inserted;
}

bool AnalysisCore::addOutputDescriptor(OutputDescriptor&& descr) {
    // Avoids duplicates
    auto [it, inserted] = outputDescriptorIndices.insert({descr.name, outputDescriptors.size()});
    if (inserted) {
        outputDescriptors.push_back(std::move(descr));
    }
    return inserted;
}

bool AnalysisCore::addAllUnknowns(const PTSave& save, ErrorConsumer& errors) {
    if (save.objName() || save.subName()) {
        // No parameters should be passed for default
        expectedSaveArgumentsError(0, false, errors);
        return false;
    }
    // Go through all variables, skip index 0 (corresponds to ground node potential),
    // add descriptors for representative nodes
    auto n = circuit.unknownCount();
    for (decltype(n) i = 1; i <= n; i++) {
        // Representative node
        auto node = circuit.reprNode(i);
        addOutputDescriptor(OutputDescriptor(OutdSolComponent, node->name(), node->name()));
    }
    savesCount++;
    return true;
}
    
bool AnalysisCore::addAllNodes(const PTSave& save, ErrorConsumer& errors) {
    if (save.objName() || save.subName()) {
        // No parameters should be passed for default
        expectedSaveArgumentsError(0, false, errors);
        return false;
    }
    // Go through all nodes 
    // add saves of corresponding variables
    auto nn = circuit.nodeCount();
    for (decltype(nn) i = 0; i < nn; i++) {
        // Node
        auto node = circuit.node(i);
        // Skip ground nodes
        if (node->checkFlags(Node::Flags::Ground)) {
            continue;
        }
        addOutputDescriptor(OutputDescriptor(OutdSolComponent, node->name(), node->name()));
    }
    savesCount++;
    return true;
}

bool AnalysisCore::addNode(const PTSave& save, ErrorConsumer& errors) {
    if (!save.objName() || save.subName()) {
        // One parameter should be passed
        expectedSaveArgumentsError(1, false, errors);
        return false;
    }
    // Create descriptor
    addOutputDescriptor(OutputDescriptor(OutdSolComponent, save.objName(), save.objName()));
    savesCount++;
    return true;
}

bool AnalysisCore::addFlow(const PTSave& save, ErrorConsumer& errors) {
    if (!save.objName() || save.subName()) {
        // One parameter should be passed
        expectedSaveArgumentsError(1, false, errors);
        return false;
    }
    // Node name <objName>:flow(br) 
    // Use br instead of branch because branch is a reserved word in Verilog-A
    auto id = Id(std::string(save.objName()) + ":flow(br)");
    // Create descriptor
    addOutputDescriptor(OutputDescriptor(OutdSolComponent, id, id));
    savesCount++;
    return true;
}

bool AnalysisCore::addInstanceOutvar(const PTSave& save, ErrorConsumer& errors) {
    if (!save.objName() || !save.subName()) {
        // Both parameters should be passed
        expectedSaveArgumentsError(2, false, errors);
        return false;
    }
    // Create descriptor
    auto name = std::string(save.objName()) + "." + std::string(save.subName());
    addOutputDescriptor(OutputDescriptor(OutdOutvar, name, save.objName(), save.subName()));
    savesCount++;
    return true;
}

bool AnalysisCore::addAllTfZin(const PTSave& save, std::unordered_map<Id,size_t>& nameMap, ErrorConsumer& errors) {
    if (save.objName() || save.subName()) {
        // No parameters should be passed for default
        expectedSaveArgumentsError(0, false, errors);
        return false;
    }
    // Go through all independent sources
    // add descriptors for TF and Zin
    auto ndev = circuit.deviceCount();
    for(decltype(ndev) idev=0; idev<ndev; idev++) {
        auto dev = circuit.device(idev);
        if (!dev->isSource()) {
            continue;
        }
        auto nmod = dev->modelCount();
        for(decltype(nmod) imod=0; imod<nmod; imod++) {
            auto mod = dev->model(imod);
            auto ninst = mod->instanceCount();
            for(decltype(ninst) iinst=0; iinst<ninst; iinst++) {
                auto inst = mod->instance(iinst);
                auto objName = inst->name();
                // Will insert only if entry does not exist
                auto ndx = nameMap.size();
                auto [it, inserted] = nameMap.insert({objName, ndx});
                // If entry is already present, get the index
                if (!inserted) {
                    ndx = it->second;
                }
                auto name1 = std::string("tf(") + std::string(objName) + ")";
                addOutputDescriptor(OutputDescriptor(OutdTf, name1, objName, ndx));
                auto name2 = std::string("zin(") + std::string(objName) + ")";
                addOutputDescriptor(OutputDescriptor(OutdZ, name2, objName, ndx));
            }
        }
    }
    savesCount++;
    return true;
}

bool AnalysisCore::addTf(const PTSave& save, std::unordered_map<Id,size_t>& nameMap, ErrorConsumer& errors) {
    if (!save.objName() || save.subName()) {
        // One parameter should be passed
        expectedSaveArgumentsError(1, false, errors);
        return false;
    }
    // Will insert only if entry does not exist
    auto ndx = nameMap.size();
    auto [it, inserted] = nameMap.insert({save.objName(), ndx});
    // If entry is already present, get the index
    if (!inserted) {
        ndx = it->second;
    }
    // Create descriptor
    auto name = std::string("tf(") + std::string(save.objName()) + ")";
    // Get index
    addOutputDescriptor(OutputDescriptor(OutdTf, name, save.objName(), ndx));
    savesCount++;
    return true;
}

bool AnalysisCore::addZin(const PTSave& save, std::unordered_map<Id,size_t>& nameMap, ErrorConsumer& errors) {
    if (!save.objName() || save.subName()) {
        // One parameter should be passed
        expectedSaveArgumentsError(1, false, errors);
        return false;
    }
    // Will insert only if entry does not exist
    auto ndx = nameMap.size();
    auto [it, inserted] = nameMap.insert({save.objName(), ndx});
    // If entry is already present, get the index
    if (!inserted) {
        ndx = it->second;
    }
    // Create descriptor
    auto name = std::string("zin(") + std::string(save.objName()) + ")";
    addOutputDescriptor(OutputDescriptor(OutdZ, name, save.objName(), ndx));
    savesCount++;
    return true;
}

bool AnalysisCore::addYin(const PTSave& save, std::unordered_map<Id,size_t>& nameMap, ErrorConsumer& errors) {
    if (!save.objName() || save.subName()) {
        // One parameter should be passed
        expectedSaveArgumentsError(1, false, errors);
        return false;
    }
    // Will insert only if entry does not exist
    auto ndx = nameMap.size();
    auto [it, inserted] = nameMap.insert({save.objName(), ndx});
    // If entry is already present, get the index
    if (!inserted) {
        ndx = it->second;
    }
    // Create descriptor
    auto name = std::string("yin(") + std::string(save.objName()) + ")";
    addOutputDescriptor(OutputDescriptor(OutdY, name, save.objName(), ndx));
    savesCount++;
    return true;
}

bool AnalysisCore::addAllNoiseContribInst(const PTSave& save, bool details, ErrorConsumer& errors) {
    if (save.objName() || save.subName()) {
        // No parameters should be passed for default
        expectedSaveArgumentsError(0, false, errors);
        return false;
    }
    // Go through all instances
    // add descriptors for total instance contribution if instance has at least one noise source
    auto ndev = circuit.deviceCount();
    for(decltype(ndev) idev=0; idev<ndev; idev++) {
        auto dev = circuit.device(idev);
        auto nmod = dev->modelCount();
        for(decltype(nmod) imod=0; imod<nmod; imod++) {
            auto mod = dev->model(imod);
            auto ninst = mod->instanceCount();
            for(decltype(ninst) iinst=0; iinst<ninst; iinst++) {
                auto inst = mod->instance(iinst);
                auto objName = inst->name();
                if (inst->noiseSourceCount()<=0) {
                    continue;
                }
                auto name = std::string("n(")+std::string(objName)+")";
                addOutputDescriptor(OutputDescriptor(OutdNoiseContribInst, name, objName, Id()));
                // Go through all entries
                // If two entries have the same name, create only one output descriptor
                if (details) {
                    for(ParameterIndex i=0; i<inst->noiseSourceCount(); i++) {
                        auto contrib = inst->noiseSourceName(i);
                        auto name = std::string("n(")+std::string(objName)+","+std::string(contrib)+")";
                        addOutputDescriptor(OutputDescriptor(OutdNoiseContribInstPartial, name, objName, contrib));
                    }
                }
            }
        }
    }
    savesCount++;
    return true;
}

void AnalysisCore::buildNoiseTable(const std::unordered_map<std::pair<Id, Id>, size_t>& contributionOffset, NoiseTable& table) {
    table.instances.clear();
    table.sources.clear();
    table.maxSources = 0;
    auto lookup = [&](Id name, Id contrib) {
        auto it = contributionOffset.find({name, contrib});
        return it!=contributionOffset.end() ? it->second : NoiseTable::noSlot;
    };
    auto ndev = circuit.deviceCount();
    for(decltype(ndev) idev=0; idev<ndev; idev++) {
        auto dev = circuit.device(idev);
        auto nmod = dev->modelCount();
        for(decltype(nmod) imod=0; imod<nmod; imod++) {
            auto mod = dev->model(imod);
            auto ninst = mod->instanceCount();
            for(decltype(ninst) iinst=0; iinst<ninst; iinst++) {
                auto inst = mod->instance(iinst);
                auto nSources = inst->noiseSourceCount();
                if (nSources<=0) {
                    continue;
                }
                auto name = inst->name();
                table.instances.push_back({inst, nSources, table.sources.size(), lookup(name, Id()), inst->noiseModulationBase()});
                for(decltype(nSources) ndx=0; ndx<nSources; ndx++) {
                    auto [e1, e2] = inst->noiseExcitation(circuit, ndx);
                    table.sources.push_back({e1, e2, lookup(name, inst->noiseSourceName(ndx)), inst->noiseSourceType(ndx)});
                }
                table.maxSources = std::max(table.maxSources, nSources);
            }
        }
    }
}

bool AnalysisCore::addNoiseContribInst(const PTSave& save, bool details, ErrorConsumer& errors) {
    if (details) {
        // Expect only one argument (nc(a))
        if (!save.objName() || save.subName()) {
            expectedSaveArgumentsError(1, false, errors);
            return false;
        }
        // Get instance
        auto instName = save.objName();
        auto inst = circuit.findInstance(instName);
        if (inst) {
            // Instance contribution
            auto name = std::string("n(") + std::string(instName) + ")";
            addOutputDescriptor(OutputDescriptor(OutdNoiseContribInst, name, save.objName()));
            savesCount++;
            // Contributions of sources
            auto nNoise = inst->noiseSourceCount();
            for(decltype(nNoise) i=0; i<nNoise; i++) {
                auto name = std::string("n(") + std::string(instName) + "," + std::string(inst->noiseSourceName(i)) + ")";
                addOutputDescriptor(OutputDescriptor(OutdNoiseContribInstPartial, name, instName, inst->noiseSourceName(i)));
                savesCount++;
            }
        }
    } else {
        // One or two arguments (n(a), n(a,b))
        if (!save.objName() && !save.subName()) {
            expectedSaveArgumentsError(1, true, errors);
            return false;
        }
        if (!save.subName()) {
            // One argument
            auto objName = save.objName();
            auto name = std::string("n(") + std::string(save.objName()) + ")";
            addOutputDescriptor(OutputDescriptor(OutdNoiseContribInst, name, save.objName()));
        } else {
            // Two arguments
            auto name = std::string("n(") + std::string(save.objName()) + "," + std::string(save.subName())+ ")";
            addOutputDescriptor(OutputDescriptor(OutdNoiseContribInstPartial, name, save.objName(), save.subName()));
        }
        savesCount++;
    }
    return true;
}
    
bool AnalysisCore::addRealVarOutputSource(bool strict, Id name, const Vector<double>& solution, Id asName, ErrorConsumer& errors) {
    // Solution vector component
    auto node = circuit.findNode(name);
    // Get unknown
    if (node) {
        auto unknown = node->unknownIndex();
        outputSources.emplace_back(&solution, node->unknownIndex(), asName ? asName : name);
    } else if (strict) {
        errors.push(CoreNodeNotFound{name});
        return false;
    } else {
        outputSources.emplace_back(asName ? asName : name);
    }
    return true;
}

bool AnalysisCore::addRealVarOutputSource(bool strict, Id name, const VectorRepository<double>& solution, Id asName, ErrorConsumer& errors) {
    // Solution vector component
    auto node = circuit.findNode(name);
    // Get unknown
    if (node) {
        auto unknown = node->unknownIndex();
        outputSources.emplace_back(&solution, node->unknownIndex(), asName ? asName : name);
    } else if (strict) {
        errors.push(CoreNodeNotFound{name});
        return false;
    } else {
        outputSources.emplace_back(asName ? asName : name);
    }
    return true;
}

bool AnalysisCore::addComplexVarOutputSource(bool strict, Id name, const Vector<Complex>& solution, size_t stride, size_t offset, Id asName, ErrorConsumer& errors) {
    // Solution vector component
    auto node = circuit.findNode(name);
    // Get unknown
    if (node) {
        auto unknown = node->unknownIndex();
        auto pos = unknown*stride+offset;
        outputSources.emplace_back(&solution, pos, asName ? asName : name);
    } else if (strict) {
        errors.push(CoreNodeNotFound{name});
        return false;
    } else {
        outputSources.emplace_back(asName ? asName : name);
    }
    return true;
}

bool AnalysisCore::addComplexVarOutputSource(bool strict, Id name, const VectorRepository<Complex>& solution, size_t stride, size_t offset, Id asName, ErrorConsumer& errors) {
    // Solution vector component
    auto node = circuit.findNode(name);
    // Get unknown
    if (node) {
        auto unknown = node->unknownIndex();
        auto pos = unknown*stride+offset;
        outputSources.emplace_back(&solution, pos, asName ? asName : name);
    } else if (strict) {
        errors.push(CoreNodeNotFound{name});
        return false;
    } else {
        outputSources.emplace_back(asName ? asName : name);
    }
    return true;
}

bool AnalysisCore::addOutvarOutputSource(bool strict, Id instance, Id outvar, Id asName, ErrorConsumer& errors) {
    auto inst = circuit.findInstance(instance);
    if (inst) {
        // Find output variable
        auto [ndx, found] = inst->outvarIndex(outvar);
        if (found) {
            auto [ok, osrc] = inst->outvarOutputSource(ndx);
            if (!ok && strict) {
                errors.push(CoreOutvarNotReadable{instance, outvar});
                return false;
            }
            osrc.setName(asName);
            outputSources.push_back(std::move(osrc));
        } else if (strict) {
            errors.push(CoreOutvarNotFound{instance, outvar});
            return false;
        }
    } else if (strict) {
        errors.push(CoreInstanceNotFound{instance});
        return false;
    } else {
        outputSources.emplace_back(asName);
    }
    return true;
}

std::tuple<bool, UnknownIndex, UnknownIndex> AnalysisCore::getDiffNodePair(Value& v, ErrorConsumer& errors) {
    if (v.type()==Value::Type::String) {
        // Output is a string
        Id id = v.val<String>();
        auto node = circuit.findNode(id);
        if (!node) {
            errors.push(CoreNodeNotFound{id});
            return std::make_tuple(false, 0, 0);
        }
        return std::make_tuple(true, node->unknownIndex(), 0);
    } else if (v.type()==Value::Type::StringVec) {
        // Output is a string vector
        Node* nodep;
        Node* noden;
        Id idp, idn;
        UnknownIndex up, un;
        StringVector& sv = v.val<StringVector>();
        switch (sv.size()) {
            case 1:
                idp = sv[0];
                nodep = circuit.findNode(idp);
                if (!nodep) {
                    errors.push(CoreNodeNotFound{idp});
                    return std::make_tuple(false, 0, 0);
                }
                return std::make_tuple(true, nodep->unknownIndex(), 0);
            case 2:
                idp = sv[0];
                nodep = circuit.findNode(idp);
                if (!nodep) {
                    errors.push(CoreNodeNotFound{idp});
                    return std::make_tuple(false, 0, 0);
                }
                up = nodep->unknownIndex();

                idn = sv[1];
                noden = circuit.findNode(idn);
                if (!noden) {
                    errors.push(CoreNodeNotFound{idn});
                    return std::make_tuple(false, 0, 0);
                }
                un = noden->unknownIndex();
                return std::make_tuple(true, up, un);
            default:
                errors.push(CoreOutputSpec{});
                return std::make_tuple(false, 0, 0);
        }
    } else {
        errors.push(CoreOutputType{});
        return std::make_tuple(false, 0, 0);
    }
}

std::tuple<bool, Instance*> AnalysisCore::getExcitation(Id name, ErrorConsumer& errors) {
    auto inst = circuit.findInstance(name);
    if (!inst) {
        errors.push(CoreInstanceNotFound{name});
        return std::make_tuple(false, nullptr);
    }
    if (!inst->model()->device()->isSource()) {
        errors.push(CoreInstanceNotSource{name});
        return std::make_tuple(false, nullptr);
    }
    return std::make_tuple(true, inst);
}

void AnalysisCore::expectedSaveArgumentsError(int expectedArgumentCount, bool atLeast, ErrorConsumer& errors) {
    errors.push(CoreSaveArguments{expectedArgumentCount, atLeast});
}

void AnalysisCore::dump(std::ostream& os) const {
    os << "  Output variables: " << "\n";
    for(auto& desc : outputDescriptors) {
        os << "    " << desc.name << "\n";
    }
}

}
