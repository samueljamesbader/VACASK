#include <filesystem>
#include <limits>
#include <numeric>
#include <algorithm>
#include "circuit.h"
#include "osdifile.h"
#include "osdidevice.h"
#include "osdimodel.h"
#include "filesystem.h"
#include "devbase.h"
#include "hierdevice.h"
#include "introspection.h"
#include "simulator.h"
#include "devbuiltins.h"
#include "common.h"


namespace NAMESPACE {

/*
2024/01/09

Suppose we have

    subckt sub1
        subckt subsub1
        ends

        x1 () subsub1
    ends

    subckt sub2
        subckt subsub2
            subckt subsubsub2
            ends

            x3 () subsubsub2
        ends

        x2 () subsub2
        x4 () sub1
    ends

    x5 () sub1

1) If circuit is built from the default toplevel definition we have the following hierarchical models
    __topdef__
    sub1
    sub1:subsub1
    sub2
    sub2:subsub2
    sub2:subsub2:subsubsub2

   There is only one toplevel instance based on __topdef__. 

   Definition lookup at instantiation of x1
     sub1:subsub1 - found
     
   Definition lookup at instantiation of x2
     sub2:subsub2 - found

   Definition lookup at instantiation of x3
     sub2:subsub2:subsubsub2 - found
     
   Definition lookup at instantiation of x4
     sub2:sub1 - not found found
     sub1 - found

   Definition lookup at instantiation of x5
     sub1 - found
   
   The following contexts are available
   1) constants context
      -- persistent, stored in the ContextStack as static member
   2) circuit variables context
      -- persistent, stored in the Circuit
   3) default toplevel instance parameters context (__topdef__)
      (accessible in all instances)
      -- persistent, stored in the Circuit
   4) hierarchical instance parameters context 
      (accessible only in that instance)
      -- not stored, built as required

2) If the circuit is built from sub2 we have the following hierarchical models
    __topdef__         - toplevel definition, does not add prefix
    sub1               - __topdef__ prefix omitted
    sub1:subsub1       - __topdef__ prefix omitted
    sub2               - toplevel definition, does not add prefix
    subsub2            - sub2 prefix omitted
    subsub2:subsubsub2 - sub2 prefix omitted
    
    There are as many toplevel instances as there were subcircuits involved in 
    building the circuit plus the toplevel instance based on __topdef__. 

    Subcircuit definitions defined inside the definition that was used for building 
    the toplevel circuit behave as if they were defined in the toplevel circuit. 

   Definition lookup at instantiation of x1 - takes place in sub1
     sub1:subsub1

   Definition lookup at instantiation of x2 - takes place in sub2
     subsub2 - found

   Definition lookup at instantiation of x3 - takes place in subsub2
     subsub2:subsubsub2 - found

   Definition lookup at instantiation of x4 - takes place in sub2
     sub1 - found
   
   Definition lookup at instantiation of x5 - takes place in __topdef__
     sub1 - found

   The following contexts are available
   1) constants context
      -- persistent, stored in the ContextStack as static member
   2) circuit variables context
      -- persistent, stored in the Circuit
   2) default toplevel instance parameters context (__topdef__)
      (accessible in all subcircuit instances)
      -- persistent, stored in the Circuit
   3) additional toplevel instance parameters context (sub2)
      (accessible only in the corresponding toplevel instance and its children)
      -- persistent, stored in the Circuit
   4) hierarchical instance parameters context 
      (accessible only in that instance)
      -- not stored, built as required

Toplevel instances have an order in which they are created. 
Suppose the order is
  1) __topdef__ (always first)
  2) sub1
  3) sub2

Changes in variables require propagation in all toplevel instances. 
Beside that toplevel instances must be checked for hierarchy change. 

Changes in __topdef__ params require propagation in all toplevel instances. 

Changes in sub2 require propagation only in sub2. 

Hierarchy change in __topdef__ requires rebuild of
of all subsequent toplevel circuits (sub1, sub2) includiong __topdef__
because toplevel models may have changed. 

Hierarchy change in a subinstance of __topdef__ does not require
a rebuild of other toplevel circuits. 

Hierarchy change in sub1 requires rebuild of sub1 and sub2.  
Hierarchy change in a subinstance of sub1 does not require
a rebuild of other toplevel circuits. 

Hierarchy change in sub2 requires rebuild of sub2. 

For all instances, but toplevel ones
1) propagate parameters on a particular hierarchical instance. 
2) check hierarchy change
3) delete hierarchy
4) rebuild hierarchy

For toplevel instances, process them starting with the default one
and proceeding in the order as additional toplevel instances were specified. 
1) Propagate circuit variables to toplevel instance's context
2) Check topology change. 
3) If topology changed, stop variable propagation, mark this instance x. 
   
4) Delete hierarchy of x and all subsequent toplevel instances in reverse order. 

5) Propagate parameters and optionally rebuild parts of subhierarchy for all toplevel instances 
   whose hierarchy has not been deleted starting with the default one and ending with the one before x. 

6) Rebuild hierarchy of toplevel instances whose hierarchy has been deleted, starting with x
   and ending with the last one specified at build time. 

API:
  Instance::enterContext()        - enters evaluation context of the instance
                                    must be called before any topology change or parameter propagation is started
  Instance::revertContext()       - leaves evaluation context of the instance
                                    must be called after all topology change or parameter propagation is finished
  Instance::topologyChanged()     - based on current state of parameters and stored 
                                    topology state report if topology changed
  Instance::propagateParameters() - propagate parameters to immediate descendants
  Instance::deleteHierarchy()     - delete subhierarchy
  Instance::buildHierarchy()      - build subhierarchy, implicitly also propagates parameters
*/

static Id loadMapId = Id::createStatic("map");
static Id loadCmdlineId = Id::createStatic("cmdline");

Circuit::Circuit(ParserTables& tab, SourceCompiler* compiler, Status& s) 
    : valid(false), tables_(tab), title_("Untitled"), 
      unknownCountExcludingGround(0), hdev(nullptr), 
      parameters(nullptr), optResolver(simOptions) {
    // Construct stuff that is common

    // Prepare parameterized expresions evaluator
    paramEvaluator_.contextStack().installCustomResolver(&optResolver);

    // Prepare variable evaluator
    variableEvaluator_.contextStack().enter(&variables);
    
    // Set title
    title_ = tables_.title();

    // Create hierarchical device (index 0)
    {
        hdev = new HierarchicalDevice("__hierarchical__", s);
        if (!hdev->checkFlags(Device::Flags::IsValid)) {
            // Destructor will delete hdev
            return;
        }
        // Add to devices 
        auto ndx = devices.size();
        devices.push_back(std::unique_ptr<Device>(hdev));
        deviceIndex[hdev->name()] = ndx;
    }

    // Create builtin devices
    std::vector<Device*> builtinDevices;
    createBuiltins(builtinDevices);
    for(auto& dev : builtinDevices) {
        if (!add(dev, s)) {
            s.extend("Failed to add builtin device.");
            for(auto d : builtinDevices) {
                delete d;
            }
            return;
        }
        dev = nullptr;
    }
    
    // Load OSDI devices
    // If device file is specified with absolute path
    //   look only at the specified absolute path
    // else
    //   if the source of the load directive is a file, not a string
    //     look in the directory where the file with the load directive is located
    //   look in the current working directory
    //   look in the module search path
    // if file is found and is not a compiled file
    //   set compiled file path to compiler output
    //   if file needs compiling
    //     compile it
    // else
    //   set compiled file path to found file
    // load compiled file
    // 
    // Options
    //   map (string vector) : [ <from1>, <to1>, <from2>, <to2>, ...]
    //   <to> is a pattern where * is replaced with <from>
    //   If <from> is "*" then all modules are matched and loaded. 
    //   If not given, loads all modules without renaming. 
    //   If [] loads nothing. 
    //   [ "*", "*"] loads all modules without renaming. 
    //   [ "*", "pfx_*" ] loads all modules and prefixes the names with "pfx_"
    //   If there are multiple pairs with <from>="*" only the first one is used.
    //   cmdline (string vector) : extra compiler arguments, appended after the platform arguments

    // for(auto itld=tables_.loads().cbegin(); itld!=tables_.loads().cend(); ++itld) {
    for(auto& itld : tables_.loads()) {
        auto fileName = itld.file();
        auto extension = std::filesystem::path(fileName).extension();
        
        const StringVector* map = nullptr;
        StringVector cmdline;

        // Get parameters
        for(auto &par : itld.parameters().values()) {
            Id nameId = par.name();
            if (nameId==loadMapId) {
                if (!par.val().isVector()) {
                    s.set(Status::BadArguments, "Parameter must be a vector.");
                    s.extend(itld.location());
                    return;
                } else if (par.val().size()>0) {
                    if (par.val().type()!=Value::Type::StringVec) {
                        s.set(Status::BadArguments, "Parameter must be a string vector.");
                        s.extend(itld.location());
                        return;
                    } else {
                        // Get map
                        map = &par.val().val<const StringVector>();
                        if (map->size() % 2 != 0) {
                            s.set(Status::BadArguments, "Name map must have an even number of elements.");
                            s.extend(itld.location());
                            return;
                        }
                    }
                }
            } else if (nameId==loadCmdlineId) {
                if (!par.val().isVector()) {
                    s.set(Status::BadArguments, "Parameter must be a vector.");
                    s.extend(itld.location());
                    return;
                } else if (par.val().size()>0) {
                    if (par.val().type()!=Value::Type::StringVec) {
                        s.set(Status::BadArguments, "Parameter must be a string vector.");
                        s.extend(itld.location());
                        return;
                    }
                    cmdline = par.val().val<const StringVector>();
                }
            } else {
                // Don't know this parameter
                s.set(Status::BadArguments, "Parameter is not supported.");
                s.extend(itld.location());
                return;
            }
        }

        // Get the canonical path of the file where the load directive is located
        auto [fs, pos, line, offset] = itld.location().data();
        auto loadDirectiveCanonicalPath = pos!=FileStack::badFileId ? fs->canonicalName(pos) : "";
            
        // Canonical path to osdi file
        std::string canonicalPath;
        bool found = false;
        
        if (std::filesystem::path(fileName).is_absolute()) {
            // Absolute path given
            found = findFile(fileName, canonicalPath);
        } else {
            // Relative path given
            
            // Try the directory of the file where the load directive was found
            if (loadDirectiveCanonicalPath.size()>0) {
                // Have canonical name of the file (input came from a file)
                auto directory = std::filesystem::path(loadDirectiveCanonicalPath).parent_path().string();
                found = findFile(fileName, canonicalPath, directory);
            }

            // Try current directory
            if (!found) {
                // Call overload with string as 3rd argument, not bool
                found = findFile(fileName, canonicalPath, std::string(""));
            }

            // Try osdi path if no success
            if (!found) {
                found = findFile(fileName, canonicalPath, Simulator::modulePath());
            }
        }
                
        // Not found
        if (!found) {
            s.set(Status::NotFound, std::string("File '")+fileName+"' not found.");
            s.extend(itld.location());
            return;
        }

        // Found file, handle compilation of supported files
        // Compiler decides where to put the compiled file and returns its path
        std::string outputPath;
        bool ok = false;
        bool compiled = false;
        if (compiler) {
            // Try compiling of needed
            std::tie(ok, compiled) = compiler->compile(loadDirectiveCanonicalPath, fileName, canonicalPath, cmdline, outputPath, s);
        } else {
            // No compilation, just assume ok, file was not compiled
            ok = true;
        }
        if (!ok) {
            s.extend(itld.location());
            return;
        }
        if (compiled) {
            canonicalPath = outputPath;
        }

        // Open possibly compiled file
        auto* osf = OsdiFile::open(canonicalPath, itld.location(), s);
        if (!osf) {
            s.set(Status::NotFound, std::string("Failed to open OSDI file '")+fileName+"'.");
            s.extend(itld.location());
            return;
        }

        // Go through devices, check in map if we want to load a device
        auto devCount = osf->deviceCount();
        for(decltype(devCount) i=0; i<devCount; i++) {
            auto devName = std::string(osf->deviceIdentifier(i));
            std::string asName;
            // Check in map
            bool accept = !map;
            if (map) {
                for(auto it=map->cbegin(); it!=map->cend(); ++it) {
                    auto& pat = *it;
                    ++it;
                    auto& xform = *it;
                    // Check pattern
                    if (pat=="*" || pat==devName) {
                        // Match, replace "*" with devName in xform
                        asName = xform;
                        while (true) {
                            auto starPos = asName.find("*");
                            if (starPos == std::string::npos) break;
                            asName.replace(starPos, 1, devName);
                        }
                        accept = true;
                        break;
                    }
                }
            } else {
                // No map, accept, keep name
                asName = devName;
            }
            if (accept) {
                auto* dev = osf->createDevice(i, asName, itld.location(), s);
                if (!add(dev, s)) {
                    s.extend("Failed to add device.");
                    s.extend(itld.location());
                    delete dev;
                    return;
                }
                auto aa = dev->name();
            }
        }
    }

    // Add variables context to paramEvaluator_ context stack
    if (!updateGlobalContext(s)) {
        return;
    }

    valid = true;
}

Circuit::~Circuit() {
    // Be careful about the order
    // Instances need models, which in turn need devices
    // Just clear structures that own objects
    instanceMap.clear();
    modelMap.clear();
    devices.clear();
    nodePool.clear();

    delete [] parameters;
}

void Circuit::clear() {
    // Do not clear variables. User might set them before elaboration
    // because they are used in parameterized expressions. 
    // elaborate() calls this method before starting elaboration. 
    
    // Be careful about the order
    // Instances need models, which in turn need devices
    instanceMap.clear();

    // Remove all model map entries
    modelMap.clear();

    // Remove all model map entries, except for the subcircuit definition entries
    // for(auto it=modelMap.begin(); it!=modelMap.end();) {
    //     auto next = it;
    //     ++next;
    //     if (it->second.get()->device() != hdev) {
    //         modelMap.erase(it);
    //     }
    //     it = next;
    // }

    // Clear lists of models under devices
    for(auto& it : devices) {
        it.get()->clearModelList();
    }

    // Invalidate instance partitioning
    evalPartitioning.clear();

    // No need to clear entity lists under models
    // as they have been deleted with them. 
    // An exception to this are subcircuit models because they were not deleted. 
    // for(auto& it : modelMap) {
    //     it.second.get()->clearInstanceList();
    // }

    // Delete nodes
    nodePool.clear();
    nodeMap.clear();

    // Global nodes
    globalNodes.clear();

    // Node order
    nodeOrder.clear();

    // Node collapsing union-find
    collapseParent.clear();

    // Unknown to representative node
    unknownToReprNode.clear();

    // Sparsity map
    sparsityMap_.clear();

    // Misc
    toplevelInstancesPT_.clear();
    toplevelModels_.clear();
    toplevelInstances_.clear(); 
    toplevelContext_.clear();
    unknownCountExcludingGround = 0;
}

NodeIndex Circuit::nodeCount() const {
    return nodeMap.size();
}

Node* Circuit::getNode(Id name, Node::Flags type, Status& s) {
    // See if it is already there
    auto existingNode = findNode(name);
    if (existingNode) {
        if ((existingNode->maskedFlags(Node::Flags::NodeTypeMask)) == type) {
            existingNode->incRef();
            return existingNode;
        } else {
            s.set(Status::Conflicting, "A node named '"+std::string(name)+"' exists but is of wrong type.");
            return nullptr;
        }
    }

    // Not there, create it
    auto node = nodePool.allocate(name, type);
    node->incRef();
    nodeMap.insert({name, node});

    // Shunting is performed on potential nodes
    if (node->maskedFlags(Node::Flags::NodeTypeMask)==Node::Flags::PotentialNode) {
        node->setFlags(Node::Flags::Shuntable);
    }

    return node;
}

bool Circuit::releaseNode(Node* node, Status& s) {
    if (!findNode(node->name())) {
        s.set(Status::NotFound, "Node '"+std::string(node->name())+"' is not owned by this circuit.");
        return false;
    }
    if (node->decRef()==0) {
        // Release node
        return remove(node, s);
    }
    return true;
}

bool Circuit::isGlobalNode(Id node) const {
    return globalNodes.find(node)!=globalNodes.end();
}

bool Circuit::addGlobal(Id name, Status& s) {
    globalNodes.insert(name);
    return true;
}

bool Circuit::addGround(Id name, Status& s) {
    auto node = getNode(name, Node::Flags::PotentialNode, s);
    if (node) {
        // Unknown index is 0 for ground nodes
        node->setUnknownIndex(0);
        node->setFlags(Node::Flags::Ground);

        // Ground nodes are global
        if (!addGlobal(name, s)) {
            return false;
        }
    }
    return node != nullptr;
}

bool Circuit::add(Device* dev, Status& s) {
    auto name = dev->name();
    decltype(deviceIndex)::iterator it = deviceIndex.find(name);
    if (it!=deviceIndex.end()) {
        auto other = devices[it->second].get();
        if (*dev==*other) {
            // Same type, same device, ignore (because we already have it)
            // Need to consume dev (i.e. delete it, store it) or return an error
            delete dev;
            return true;
        } else {
            // Not same type, same device, this is bad
            s.set(Status::Redefinition, std::string("A device with name '")+std::string(dev->name())+"' already exists.");
            if (other->location()) {
                s.extend("The existing device was first defined here");
                s.extend(other->location());
            }
            return false;
        }
    } 
    devices.emplace_back(dev);
    deviceIndex.emplace(name, devices.size() - 1);
    return true;
}

bool Circuit::add(Model* mod, Status& s) {
    auto [it, inserted] = modelMap.insert({mod->name(), nullptr});
    if (!inserted) {
        s.set(Status::Redefinition, "A model/subcircuit with name '"+std::string(mod->name())+"' already exists.");
        s.extend(mod->location());
        if (it->second->location()) {
            s.extend("The existing model/subcircuit was defined here");
            s.extend(it->second->location());
        }
        return false;
    }
    it->second.reset(mod);
    return true;
}

bool Circuit::add(Instance* inst, Status& s) {
    auto [it, inserted] = instanceMap.insert({inst->name(), nullptr});
    if (!inserted) {
        s.set(Status::Redefinition, "An instance with name '"+std::string(inst->name())+"' already exists.");
        s.extend(inst->location());
        if (it->second->location()) {
            s.extend("The existing instance was first defined here");
            s.extend(it->second->location());
        }
        return false;
    }
    it->second.reset(inst);
    return true;
}

size_t Circuit::instanceCount() const {
    return instanceMap.size();
}

size_t Circuit::subcircuitInstanceCount() const {
    if (!hdev) {
        return 0;
    } else {
        return hdev->instanceCount();
    }
}

bool Circuit::remove(Node* node, Status& s) {
    auto name = node->name();
    auto checkNode = findNode(name);
    if (!checkNode || checkNode!=node) {
        s.set(Status::NotFound, "Node '"+std::string(name)+"' is not owned by this circuit.");
        return false;
    }
    nodeMap.erase(name);
    nodePool.free(node);
    return true;
}

bool Circuit::remove(Instance* instance, Status& s) {
    auto name = instance->name();
    auto checkInstance = findInstance(name);
    if (!checkInstance || checkInstance!=instance) {
        s.set(Status::NotFound, "Instance '"+std::string(name)+"' is not owned by this circuit.");
        return false;
    }
    instanceMap.erase(name);
    return true;
}

bool Circuit::remove(Model* model, Status& s) {
    auto name = model->name();
    auto checkModel = findModel(name);
    if (!checkModel || checkModel!=model) {
        s.set(Status::NotFound, "Model '"+std::string(name)+"' is not owned by this circuit.");
        return false;
    }
    modelMap.erase(name);
    return true;
}

const Node* Circuit::findNode(Id name) const {
    auto it=nodeMap.find(name);
    if (it==nodeMap.end()) {
        return nullptr;
    }
    return it->second;
}

const Device* Circuit::findDevice(Id name, int* index) const {
    auto it = deviceIndex.find(name);
    if (it!=deviceIndex.end()) {
        if (index) {
            *index = it->second;
        }
        return devices[it->second].get();
    }
    return nullptr;
}

const Model* Circuit::findModel(Id name) const {
    auto it = modelMap.find(name);
    if (it!=modelMap.end()) {
        return it->second.get();
    }
    return nullptr;
}

const Instance* Circuit::findInstance(Id name) const {
    auto it = instanceMap.find(name);
    if (it!=instanceMap.end()) {
        return it->second.get();
    }
    return nullptr;
}

bool Circuit::buildEntityLists(Status& s) {
    // Entity lists change, invalidate instance partitioning
    evalPartitioning.clear();
    for(auto& it : devices) {
        it.get()->clearModelList();
    }
    // Name order: map order depends on Id numbering and would change eval/load roundoff
    struct CstrLess nameLess;
    std::vector<std::pair<const char*, Model*>> modelOrder;
    modelOrder.reserve(modelMap.size());
    for(auto& it : modelMap) {
        modelOrder.emplace_back(it.first.c_str(), it.second.get());
    }
    std::sort(modelOrder.begin(), modelOrder.end(), [&](auto& a, auto& b) { return nameLess(a.first, b.first); });
    for(auto& [name, modelPtr] : modelOrder) {
        modelPtr->clearInstanceList();
        modelPtr->device()->addModel(modelPtr);
    }
    std::vector<std::pair<const char*, Instance*>> instanceOrder;
    instanceOrder.reserve(instanceMap.size());
    for(auto& it : instanceMap) {
        instanceOrder.emplace_back(it.first.c_str(), it.second.get());
    }
    std::sort(instanceOrder.begin(), instanceOrder.end(), [&](auto& a, auto& b) { return nameLess(a.first, b.first); });
    for(auto& [name, instPtr] : instanceOrder) {
        instPtr->model()->addInstance(instPtr);
    }
    // Does any device with hidden state have instances
    clearFlags(Flags::HiddenState);
    for(auto& it : devices) {
        if (it->checkFlags(Device::Flags::HiddenState) && it->instanceCount()>0) {
            setFlags(Flags::HiddenState);
            break;
        }
    }
    // Does any device with gated global events have instances
    clearFlags(Flags::GatedGlobalEvents);
    for(auto& it : devices) {
        if (it->checkFlags(Device::Flags::GatedGlobalEvents) && it->instanceCount()>0) {
            setFlags(Flags::GatedGlobalEvents);
            break;
        }
    }
    // Does any device using final_step have instances
    clearFlags(Flags::FinalStep);
    for(auto& it : devices) {
        if (it->checkFlags(Device::Flags::FinalStep) && it->instanceCount()>0) {
            setFlags(Flags::FinalStep);
            break;
        }
    }
    return true;
}

HierarchicalModel* Circuit::processSubcircuitDefinition(
    HierarchicalModel* parentModel, 
    const PTSubcircuitDefinition& def, 
    const std::unordered_set<Id>* toplevelDefIds, 
    const std::string& topDefName, 
    const std::string& pathPrefix, 
    int depth, 
    Status& s
) {
    auto name = def.name();

    // Toplevel definition names are
    // <topDefName> ... for default toplevel definition
    // <topDefName>(<name>) ... extra toplevel definitions
    // <def1>::<def2>::...::<name> ... for all other definitions
    // def1, def2, ... represent the path from the first hierarchical model below the toplevel
    // to the hierarchical model <name>.
    // Hierarchical models defined in toplevel hierarchical models are not prefixed. 
    // Hierarchical models defined inside hierarchical models that are defined inside the toplevel 
    // hierarchical models are the first ones that have their names prefixed. 
    // 
    // Note that the separator is a double colon (::). 
    // This way paths to non-global hierarchical models cannot conflict 
    // with paths to non-global ordinary models and instances. 
    
    // Do we treat this definition as a toplevel definition? 
    bool asToplevel;
    std::string childrenPathPrefix;
    if (depth==0) {
        // At depth 0 (default toplevel definition) we treat it as toplevel definition
        asToplevel = true;
        // Definition name 
        name = topDefName;
        // Definition names of children are not prefixed with definition path
        childrenPathPrefix = "";
    } else if (depth==1 && toplevelDefIds->contains(name)) {
        // depth is 1 and definition name is in toplevelDefNames - we treat it as toplevel definition
        asToplevel = true;
        // Definition name is <topDefName>(<name>)
        name = topDefName+"("+std::string(name)+")"; 
        // Definition names of children are not prefixed with definition path
        childrenPathPrefix = "";
    } else {
        // All others are treated as ordinary definitions and prefix children with definition path
        asToplevel = false;
        // Definition name - prefix with pathPrefix if pathPrefix has nonzero legth
        if (pathPrefix.size()>0) {
            name = pathPrefix + "::" + std::string(name);
        }
        // Children path prefix is the name of the definition
        childrenPathPrefix = std::string(name);
    }
    
    // Create definition, no instance is the parent - all subcircuit definitions are toplevel objects and appear in no children list
    // Therefore they cannot be deleted when deleteHierarchy() is called. 
    auto hierarchicalModel = new HierarchicalModel(hdev, name, nullptr, parentModel, childrenPathPrefix, def, s);
    // std::cout << hierDefName << "\n";
    if (!hierarchicalModel->checkFlags(Model::Flags::IsValid)) {
        // Need to delete it manually because it is not stored in modelMap
        delete hierarchicalModel;
        return nullptr;
    }

    // Store it in modelMap
    if (!add(hierarchicalModel, s)) {
        return nullptr;
    }

    // Now process all definitions that were defined inside this definition
    for(auto& it : def.subDefs()) {
        if (!processSubcircuitDefinition(hierarchicalModel, *(it.get()), toplevelDefIds, topDefName, childrenPathPrefix, depth+1, s)) {
            return nullptr;
        }
    }

    return hierarchicalModel;
}

bool Circuit::buildTopInstance(HierarchicalModel* model, Id name, Context& context, Status& s) {
    // Fake parser table entry
    toplevelInstancesPT_.push_back(
        std::move(
            PTInstance(
                name, model->name(), 
                PTIdentifierList({}), PTParameters(), Loc::bad
            )
        )
    );
    InstantiationData idata;
    auto inst = model->createInstance(*this, nullptr, paramEvaluator_, &context, toplevelInstancesPT_.back(), idata, s);
    if (!inst) {
        return false;
    }
    toplevelInstances_.push_back(static_cast<HierarchicalInstance*>(inst));
    return true;
}

bool Circuit::elaborate(
    const std::vector<Id>& toplevelDefinitions, 
    const std::string& topDefName, const std::string& topInstName, 
    DeviceRequests* devReq, 
    Status& s
) { 
    auto t0 = Accounting::wclk();
    tables_.accounting().acctNew.elab++;
    
    clear();
    clearFlags(Flags::Elaborated);

    // Set options
    // if (opt) {
    //     // Options given
    //     simOptions.core() = *opt;
    // } else {
    //     // No option given, reset to defaults
    //     simOptions.core() = SimulatorOptions();
    // }

    // Convert vector to set
    std::unordered_set<Id> defIdSet(toplevelDefinitions.begin(), toplevelDefinitions.end());

    // This also creates definitions defined inside toplevel definition. 
    // Definitions that were specified in toplevelDefinitions are processed differently,  
    // that is definitions defined within them are not prefixed 
    // (i.e. behave as if they were defined in the toplevel definition). 
    defaultToplevelModel_ = processSubcircuitDefinition(nullptr, tables_.defaultSubDef(), &defIdSet, topDefName, "", 0, s);
    if (!defaultToplevelModel_) {
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }
    
    // Now we are ready to build the circuit
    
    // Set up ground nodes
    for(auto it=tables_.groundNodes().cbegin(); it!=tables_.groundNodes().cend(); ++it) {
        if (!addGround(it->name(), s)) {
            s.set(Status::CreationFailed, "Failed to add ground node '"+std::string(it->name())+"'.");
            tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
            return false;
        }
    }

    // Set up global nodes
    for(auto& it : tables_.globalNodes()) {
        if (!addGlobal(it.name(), s)) { 
            s.set(Status::CreationFailed, "Failed to add global node '"+std::string(it.name())+"'.");
            tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
            return false;
        }
    }

    // Default toplevel circuit is always built
    toplevelModels_.push_back(defaultToplevelModel_);
    // First look up all definitions
    for(auto& defName : toplevelDefinitions) {
        auto actualName = topDefName + "(" + std::string(defName) +")";
        auto model = findModel(actualName);
        if (!model) {
            s.set(Status::BadArguments, "Subcircuit definition '"+std::string(defName)+"' not found.\nOnly subcircuit definitions from the default toplevel circuit can be used.");
            tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
            return false;
        }
        if (!model->device()->isHierarchical()) {
            s.set(Status::BadArguments, "'"+std::string(defName)+"' is not a subcircuit definition.");
            tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
            return false;
        }
        HierarchicalModel* hMod = static_cast<HierarchicalModel*>(model);
        // Add to toplevel models
        toplevelModels_.push_back(hMod);
    }
    // Toplevel context
    auto n = toplevelModels_.size();
    toplevelContext_.resize(n);
    for(auto it : toplevelContext_) {
        it.clear();
    }
    // Get stack marker to which we return in case of failure
    size_t contextMarker = paramEvaluator_.contextMarker();
    // Next, build all toplevel instances
    for(decltype(n) i=0; i<n; i++) {
        auto model = toplevelModels_[i];
        Id instanceName;
        if (i==0) {
            // Default subcircuit definition has instance name equal to topInstName
            instanceName = topInstName;
        } else {
            // Other subcircuit definitions have instance name topInstName(name)
            instanceName = topInstName+"("+std::string(toplevelDefinitions[i-1])+")";
        }
        HierarchicalModel* hMod = static_cast<HierarchicalModel*>(model);
        if (!buildTopInstance(hMod, instanceName, toplevelContext_[i], s)) {
            // Revert to context stack state before building
            Instance::revertContext(*this, contextMarker);
            tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
            return false;
        }
        // For second and all further toplevel instances the context
        // of default toplevel circuit is global. So insert it into 
        // the context stack and add it to the search path, but do not rebuild it. 
        // Do this only once for all toplevel instances when the first 
        // non-default toplevel instance is built. 
        if (i==0) {
            toplevelInstances_[0]->enterContext(*this, &(toplevelContext_[0]), true, false, s);
        }   
    }
    // Revert to context stack state before building
    Instance::revertContext(*this, contextMarker);
    
    // At this point all models and instances are created and all parameters are set. 

    // Build entity lists
    if (!buildEntityLists(s)) {
        s.extend("Initial entity list building failed.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // Order nodes
    if (!nodeOrdering(s)) {
        s.extend("Initial node ordering failed.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // We do a full setup
    CommonData commons;
    // Fill commons with current simulator options because setup() needs them. 
    commons.fromOptions(simOptions.core());

    // Force full setup, force initialization of hidden state
    auto [ok, unknownsChanged, sparsityChanged] = setup(commons, true, true, devReq, s);
    if (!ok) {
        s.extend("Initial circuit setup failed.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // Assign unknowns to nodes
    if (!mapUnknowns(s)) {
        s.extend("Initial unknown mapping failed.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // Build sparsity pattern and states vector entries
    if (!buildSparsityAndStates(s)) {
        s.extend("Initial sparsity pattern creation and states allocation failed.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }


    // We enumerate Jacobian entries
    if (!enumerateSystem(s)) {
        s.extend("System enumeration failed.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // No need to build tolerances, analyses will do that

    // Sanity checks

    // Check if number of nodes is nonzero
    if (nodeCount()<=0) {
        s.set(Status::NotFound, "Circuit has no nodes.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // Check if number of unknowns is nonzero
    if (unknownCount()<=0) {
        s.set(Status::NotFound, "Circuit has no unknowns.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }

    // Check if there is at least one nonzero entry in sparsity map
    if (sparsityMap_.size()<=0) {
        s.set(Status::NotFound, "Sparsity pattern has no nonzero entries.");
        tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0);
        return false;
    }
    
    // Circuit is in consistent state
    // Mark that by clearing flags
    clearFlags(Flags::VariablesChanged);
    clearFlags(Flags::HierarchyAffectingOptionsChanged);
    clearFlags(Flags::MappingAffectingOptionsChanged);
    clearFlags(Circuit::Flags::HierarchyParametersChanged);

    // Mark circuit as elaborated
    setFlags(Flags::Elaborated);

    tables_.accounting().acctNew.telab += Accounting::wclkDelta(t0); 
    return true;
}

std::tuple<bool, bool, bool> Circuit::setup(CommonData& commons, bool forceFull, bool forceHiddenState, DeviceRequests* devReq, Status& s) {
    // Do setup
    bool unknownsChanged = false;
    bool sparsityChanged = false;
    for(auto& dev : devices) {
        auto [ok, tmpUnknowns, tmpSparsity] = dev->setup(*this, commons, forceFull, forceHiddenState, devReq, s);
        unknownsChanged |= tmpUnknowns;
        sparsityChanged |= tmpSparsity;
        if (!ok) {
            return std::make_tuple(false, unknownsChanged, sparsityChanged);
        }
    }
    return std::tuple(true, unknownsChanged, sparsityChanged);
}

// Set static tolerances
bool Circuit::setStaticTolerances(CommonData& commons, Status& s) {
    // Reset tolerances
    commons.resetTolerances(unknownCountExcludingGround);
    
    // tolmode = spice, va are handled by setStaticTolerances()
    for(auto& dev : devices) {
        auto ok = dev->setStaticTolerances(*this, commons, s);
        if (!ok) {
            return false;
        }
    }

    // Do defaulting for tolmode = mixed
    auto& options = simOptions.core();
    if (options.tolmode==SimulatorOptions::tolmodeMixed) {
        for(UnknownIndex i=0; i<=unknownCountExcludingGround; i++) {
            // Get representative node
            auto rn = unknownToReprNode[i];
            if (rn->checkFlags(Node::Flags::FlowNode)) {
                // Flow node
                // Unknown is spice voltage (vntol, fluxtol)
                // Residual is spice current (abstol, chgtol)
                commons.defaultTolerances(i, 
                    NatureTolerance(NatureRegistry::spiceVoltage, options.vntol), 
                    NatureTolerance(NatureRegistry::spiceFlux, options.fluxtol), 
                    NatureTolerance(NatureRegistry::spiceCurrent, options.abstol), 
                    NatureTolerance(NatureRegistry::spiceCharge, options.chgtol)
                );
            } else {
                // Potential node
                // Unknown is spice current (abstol, chgtol)
                // Residual is spice voltage (vntol, fluxtol)
                commons.defaultTolerances(i, 
                    NatureTolerance(NatureRegistry::spiceCurrent, options.abstol), 
                    NatureTolerance(NatureRegistry::spiceCharge, options.chgtol), 
                    NatureTolerance(NatureRegistry::spiceVoltage, options.vntol), 
                    NatureTolerance(NatureRegistry::spiceFlux, options.fluxtol)
                );
            }
        }
    }

    // Scale with abstolscale
    commons.scaleTolerances(options.tolscale);
    
    return true;
}

bool Circuit::preAnalysis(Status& s) {
    // Do pre-analysis computations
    for(auto& dev : devices) {
        if (!dev->preAnalysis(*this, s)) {
            return false;
        }
    }
    return true;
}

// Find the root of the union-find tree the unknown belongs to (path halving)
UnknownIndex Circuit::collapseFind(UnknownIndex u) {
    while (collapseParent[u]!=u) {
        collapseParent[u] = collapseParent[collapseParent[u]];
        u = collapseParent[u];
    }
    return u;
}

std::tuple<bool, double, Int> Circuit::accept(double time, double dt) {
    // Accept the last evaluated solution, collect the lowest timestep bound
    // and the lowest nonnegative discontinuity
    double boundStep = std::numeric_limits<double>::infinity();
    Int discontinuity = -1;
    for(auto& dev : devices) {
        if (!dev->checkFlags(Device::Flags::HiddenState)) {
            continue;
        }
        auto [ok, devBoundStep, devDiscontinuity] = dev->accept(*this, time, dt);
        if (!ok) {
            return std::make_tuple(false, boundStep, discontinuity);
        }
        boundStep = std::min(boundStep, devBoundStep);
        if (devDiscontinuity>=0 && (discontinuity<0 || devDiscontinuity<discontinuity)) {
            discontinuity = devDiscontinuity;
        }
    }
    return std::make_tuple(true, boundStep, discontinuity);
}

bool Circuit::reset(CommonData& commons, DeviceRequests* devReq, Status& s) {
    // Reset hidden state
    for(auto& dev : devices) {
        if (!dev->checkFlags(Device::Flags::HiddenState)) {
            continue;
        }
        if (!dev->reset(*this, commons, devReq, s)) {
            return false;
        }
    }
    return true;
}

// Driver function for collapsing two nodes, called by instances
bool Circuit::collapseNodes(Node* n1, Node* n2, Status& s) {
    // Collapsing node to itself, nothing to do
    if (n1==n2) {
        return true;
    }

    // Get the roots of the unknowns
    auto u1 = collapseFind(n1->unknownIndex());
    // Assume node2 is ground (root 0)
    decltype(u1) u2 = 0;
    if (n2) {
        u2 = collapseFind(n2->unknownIndex());
    }

    // If the two unknowns are the same we have nothing to do
    if (u1==u2) {
        return true;
    }

    // Reorder so that u1<u2, the smaller root wins
    if (u2<u1) {
        auto tmp = u1;
        u1 = u2;
        u2 = tmp;
    }

    // Join the two trees
    collapseParent[u2] = u1;

    return true;
}

bool Circuit::usesIllegalDeviceFeatures(Device::Flags prohibitedFeatures, Device::Flags exceptions, ErrorConsumer& ec) {
    for(size_t i=0; i<deviceCount(); i++) {
        auto* d = device(i);
        if (d->anyFlags(exceptions)) {
            continue;
        }
        if (d->instanceCount()>0 && d->anyFlags(prohibitedFeatures)) {
            auto matched = d->flags() & prohibitedFeatures;
            std::string txt;
            if (bool(matched & DeviceFlags::Absdelay)) {
                txt += std::string((txt.size() ? ", " : "")) + "delay";
            }
            if (bool(matched & DeviceFlags::VariableAbsdelay)) {
                txt += std::string((txt.size() ? ", " : "")) + "variable delay";
            }
            if (bool(matched & DeviceFlags::UsesAbstime)) {
                txt += std::string((txt.size() ? ", " : "")) + "depends on time";
            }
            if (bool(matched & DeviceFlags::HiddenState)) {
                txt += std::string((txt.size() ? ", " : "")) + "hidden state";
            }
            if (bool(matched & DeviceFlags::GatedGlobalEvents)) {
                txt += std::string((txt.size() ? ", " : "")) + "gated global events";
            }
            ec.push(CircuitIllegalDeviceFeatures{d->name(), std::move(txt)});
            return true;
        }
    }
    return false;
}

std::tuple<bool, bool> Circuit::createJacobianEntry(Node* ne, Node* nu, EntryFlags f, Status& s) {
    // Map nodes to equation, unknown pair
    auto e = ne->unknownIndex();
    auto u = nu->unknownIndex();

    // if e or u correspond to ground, create no entry, 
    // but indicate everything is OK
    if (!e || !u) {
        return std::make_tuple(false, true);
    }

    // Mark unknown as used in reactive residual
    if ((f & EntryFlags::Reactive) != 0) {
        unknownUsedInReactiveResidual[u] = 1;
    }

    // Create entry
    auto [newEntry, ok] = sparsityMap_.insert(e, u, f);
    if (!ok) {
        s.set(Status::CreationFailed, "Failed to create matrix entry.");
    }

    return std::make_tuple(newEntry, ok);
}

GlobalStorageIndex Circuit::allocateStates(LocalStorageIndex n) {
    auto retval = statesCount_;
    statesCount_ += n;
    return retval;
}

GlobalStorageIndex Circuit::allocateDeviceStates(LocalStorageIndex n) {
    auto retval = deviceStatesCount_;
    deviceStatesCount_ += n;
    return retval;
}

GlobalStorageIndex Circuit::allocateDelayHistory(LocalStorageIndex n) {
    auto retval = delayHistoryCount_;
    delayHistoryCount_ += n;
    return retval;
}

GlobalStorageIndex Circuit::allocateNoiseModulationSlots(LocalStorageIndex n) {
    auto retval = noiseModulationSlotsCount_;
    noiseModulationSlotsCount_ += n;
    return retval;
}

bool Circuit::nodeOrdering(Status& s) {
    // Build node order vector
    nodeOrder.clear();
    for(auto& it : nodeMap) {
        nodeOrder.push_back(it.second);
    }
    
    // Sort nodes
    // Primary criterion: ground nodes before non-ground nodes
    // Secondary criterion: node name (lexicographically)
    struct {
        bool operator()(Node* a, Node* b) { 
            struct CstrLess nameComparison;
            // a ground, b not ground
            if (a->checkFlags(Node::Flags::Ground) && !b->checkFlags(Node::Flags::Ground)) {
                return true;
            }
            // a not ground, b ground
            if (!a->checkFlags(Node::Flags::Ground) && b->checkFlags(Node::Flags::Ground)) {
                return false;
            }
            // Both either ground or not ground, compare names
            return nameComparison(a->name().c_str(), b->name().c_str()); 
        };
    } nodeComparison;
    std::sort(nodeOrder.begin(), nodeOrder.end(), nodeComparison);

    // Do we have at least one node
    if (nodeOrder.size()<=0) {
        s.set(Status::NotFound, "No nodes defined.");
        return false;
    }
    
    // Do we have at least one ground node
    if (!nodeOrder[0]->checkFlags(Node::Flags::Ground)) {
        s.set(Status::NotFound, "No ground node defined.");
        return false;
    }

    return true;
}

bool Circuit::mapUnknowns(Status& s) {
    // Assign unknown numbers to nodes, ground nodes are 0, the rest are enumerated starting with 1. 
    // This enumeration is temporary because node collapsing will change it. 
    UnknownIndex nodeNumber = 1;
    for(auto it=nodeOrder.begin(); it!=nodeOrder.end(); ++it) {
        if ((*it)->checkFlags(Node::Flags::Ground)) {
            (*it)->setUnknownIndex(0);
        } else {
            (*it)->setUnknownIndex(nodeNumber);
            nodeNumber++;
        }
    }
    
    // Reset internal structures
    auto nNodes = nodeOrder.size();
    collapseParent.clear();

    // Check number of nodes
    if (nodeMap.size()>std::numeric_limits<NodeIndex>::max()) {
        throw std::length_error("Too many nodes.");
    }

    // Prepare the union-find forest, one entry per unknown
    collapseParent.resize(nodeNumber);
    std::iota(collapseParent.begin(), collapseParent.end(), 0);

    // Do node collapsing
    for(auto& dev : devices) {
        if (!dev.get()->collapseNodes(*this, s)) {
            return false;
        }
    }

    // Relabel nodes with the root of their collapse component
    for(auto* n : nodeOrder) {
        n->setUnknownIndex(collapseFind(n->unknownIndex()));
    }

    // Create a vector of booleans indicating that an unknown number is present. 
    // There are at most as many unknowns as there are nodes. 
    // Assume by default a number is not present. 
    std::vector<bool> unknownToRenumber(nNodes, false);

    // Fill the vector
    for(auto it : nodeMap) {
        unknownToRenumber[it.second->unknownIndex()] = true;
    }

    // Prepare a vector holding new unknown numbers coresponding to old ones
    std::vector<UnknownIndex> newUnknownIndex(nNodes, 0);
    UnknownIndex atUnknown = 0;
    for(UnknownIndex i=0; i<nNodes; i++) {
        if (unknownToRenumber[i]) {
            newUnknownIndex[i] = atUnknown;
            atUnknown++;
        }
    }

    // Assign new unknown indices to nodes
    for(auto it : nodeMap) {
        auto oldUnknownIndex = it.second->unknownIndex();
        it.second->setUnknownIndex(newUnknownIndex[oldUnknownIndex]);
    }

    // We don't need the forest anymore
    collapseParent.clear();

    // Set number of unknowns (do not count ground).
    // atUnknown includes the ground slot at index 0, so subtract it; guard the
    // unsigned subtraction against the degenerate atUnknown==0 case.
    unknownCountExcludingGround = atUnknown>0 ? atUnknown-1 : 0;

    // Create mapping from unknown to representative node
    // Go through all nodes, prefer nodes that are not internal
    // Prefer nodes with lower node index (scan odering in reverse)
    unknownToReprNode.resize(atUnknown, nullptr);
    for(auto it=nodeOrder.rbegin(); it!=nodeOrder.rend(); ++it) {
        auto node = *it;
        auto unknownIndex = node->unknownIndex();
        auto existingNode = unknownToReprNode[unknownIndex];
        if (!existingNode) {
            // No node assigned yet
            unknownToReprNode[unknownIndex] = node;
        } else if (
            existingNode->checkFlags(Node::Flags::InternalDeviceNode)==node->checkFlags(Node::Flags::InternalDeviceNode)
        ) {
            // Both nodes are either internal or not internal
            // Replace the existing node because we prefer lower node index
            unknownToReprNode[unknownIndex] = node;
        } else if (
            existingNode->checkFlags(Node::Flags::InternalDeviceNode) &&
            !node->checkFlags(Node::Flags::InternalDeviceNode)
        )  {
            // Existing node is internal, new node is not internal
            // Replace existing node because we prefer non-internal nodes
            unknownToReprNode[unknownIndex] = node;
        }
    }

    // Prepare residual contribution counts
    resistiveResidualContribCount.assign(atUnknown, 0);
    reactiveResidualContribCount.assign(atUnknown, 0);

    return true;
}

bool Circuit::buildSparsityAndStates(Status& s) {
    // Clear sparsity map
    sparsityMap_.clear();

    // Clear flags marking unknowns used in reactive residual
    unknownUsedInReactiveResidual.assign(unknownCountExcludingGround+1, 0);

    // Create Jacobian entries, allocate state vector slots
    statesCount_ = 0;
    deviceStatesCount_ = 0;
    delayHistoryCount_ = 0;
    noiseModulationSlotsCount_ = 0;
    for(auto& dev : devices) {
        if (!dev.get()->populateStructures(*this, s)) {
            return false;
        }
    }

    // Add diagonal entries, assume diagonal entries are all resistive
    for(decltype(unknownCountExcludingGround) i=1; i<=unknownCountExcludingGround; i++) {
        Node* node = unknownToReprNode[i];
        auto [ptr, ok] = createJacobianEntry(node, node, EntryFlags::Resistive, s);
        if (!ok) {
            return false;
        }
    }

    return true;
}

bool Circuit::enumerateSystem(Status& s) {
    // Enumerate Jacobian entries
    sparsityMap_.enumerate();
    
    // Sparsity pattern creation and Jacobian/states binding is done in analysis

    return true;
}

// TODO: add delay lines, update analysis cores
bool Circuit::bind(
    CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
    CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
    DelayLines* delayLines, 
    ErrorConsumer& ec
) {
    // Call bind() for all devices
    for(auto& dev : devices) {
        if (!dev.get()->bind(
            *this, 
            matResist, compResist, mepResist, 
            matReact, compReact, mepReact, 
            delayLines, 
            ec
        )) {
            return false;
        }
    }
    return true;
}

bool Circuit::applyInstanceFlags(Instance::Flags fClear, Instance::Flags fSet) {
    for(auto& it : instanceMap) {
        if (fClear!=Instance::NoFlags) {
            it.second.get()->clearFlags(fClear);
        }
        if (fSet!=Instance::NoFlags) {
            it.second.get()->setFlags(fSet);
        }
    }
    return true;
}

bool Circuit::evalAndLoad(CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, bool (*deviceSelector)(Device*), ErrorConsumer& errors) {
    auto t0 = Accounting::wclk();
    tables_.accounting().acctNew.evalload++; 
    
    if (evalSetup) {
        if (!evalSetup->initialize()) {
            tables_.accounting().acctNew.tevalload += Accounting::wclkDelta(t0);
            return false;
        }
        // Clear flags and bounds in common data
        evalSetup->clearInstanceFlags();
        evalSetup->clearBounds();
    }
    if (loadSetup) {
        if (!loadSetup->initialize()) {
            tables_.accounting().acctNew.tevalload += Accounting::wclkDelta(t0);
            return false;
        }
    }

    bool retval;
    if (Simulator::nCpu()>1 && evalSetup && !deviceSelector) {
        // Do parallel run only if we have more than 1 CPU, no device selector, and we are evaluating
        retval = evalAndLoadParallel(commons, evalSetup, loadSetup, errors);
    } else {
        // Serial run
        retval = evalAndLoadSerial(commons, evalSetup, loadSetup, deviceSelector, errors);
    }

    tables_.accounting().acctNew.tevalload += Accounting::wclkDelta(t0);
    return retval;
}

bool Circuit::evalAndLoadSerial(CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, bool (*deviceSelector)(Device*), ErrorConsumer& errors) {
    // Enable accounting on device basis
    size_t ndx = 0;
    Accounting::Timepoint td0;
    
    if constexpr(devacct) {
        // Last entry is for overhead, count does not change so on first resize this initializes vector to 0
        tables_.accounting().devEvalLoadCalls.resize(devices.size()+1, 0);
        tables_.accounting().devEvalLoadTimes.resize(devices.size()+1, 0);
        // Measure overhead
        td0 = Accounting::wclk();
        tables_.accounting().devEvalLoadTimes.back() += Accounting::wclkDelta(td0);
        tables_.accounting().devEvalLoadCalls.back()++;
    }

    bool retval = true;
    bool first = true;
    for(auto& dev : devices) {
        // Skip first device (this is always the Hierarchical device)
        // Will save some time
        if (first) {
            first = false;
            if constexpr(devacct) {
                ndx++;
            }
            continue;
        }
        auto* devPtr = dev.get();
        if (devPtr->instanceCount()==0)  {
            // Do nothing
        } else if ((!deviceSelector || deviceSelector(dev.get()))) {
            if constexpr(devacct) {
                td0 = Accounting::wclk();
            }
            if (!devPtr->evalAndLoad(*this, commons, evalSetup, loadSetup, errors)) {
                retval = false;
                break;
            }
            if constexpr(devacct) {
                tables_.accounting().devEvalLoadTimes[ndx] += Accounting::wclkDelta(td0);
                tables_.accounting().devEvalLoadCalls[ndx]++;
            }
        }
        if constexpr(devacct) {
            ndx++;
        }
    }
    
    return retval;
}

bool Circuit::evalAndLoadParallel(CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, ErrorConsumer& errors) {
    // Enable accounting on device basis
    auto tdEval = Accounting::wclk();

    // Initialize thread data
    if (!evalSetup->initializeThreads(Simulator::nCpu())) {
        return false;
    }

    // Compute number of batches
    size_t batchesPerCpu = simOptions.core().omp_evbatches;
    size_t nBatches = Simulator::nCpu()*batchesPerCpu;

    // Too many batches, reduce oversubscribe, minimum is 1
    if (nBatches>primitiveInstanceCount()) {
        // Decrease oversubscribe
        auto newBatchesPerCpu = primitiveInstanceCount()/Simulator::nCpu();
        if (newBatchesPerCpu<1) {
            newBatchesPerCpu = 1;
        }
        nBatches = Simulator::nCpu()*newBatchesPerCpu;
        // If we have more CPUs than batches, just leave some CPUs without work. 
    }

    // Do we have correct instance partitioning? 
    // There is one less partition than entries due to sentinel
    // Partitioner creates at most one partition per instance
    auto expectedPartitions = std::min(nBatches, primitiveInstanceCount());
    if (evalPartitioning.size()==0 || evalPartitioning.size()-1!=expectedPartitions) {
        // No, partition now, uniform partitioning
        partitionInstances(nBatches);
    }

    // Number of available CPUs
    // Number of threads in parallel evaluation
    auto availableCpus = Simulator::nCpu();

    // Prepare and clear error stacks and statuses
    auto usingErrorStack = errors.isErrorStack();
    if (usingErrorStack) {
        threadErrorStack.resize(availableCpus);
        for(auto& es : threadErrorStack) {
            es.clear();
        }
    } else {
        threadStatus.resize(availableCpus);
        for(auto& s : threadStatus) {
            s.clear();
        }
    }
    
    auto nDev = devices.size();

    if constexpr(devacct) {
        // Prepare and clear per-thread statistics
        threadDevEvalLoadCalls.resize((nDev+1)*availableCpus);
        threadDevEvalLoadTimes.resize((nDev+1)*availableCpus);

        zero(threadDevEvalLoadCalls);
        zero(threadDevEvalLoadTimes);
        
        // Common statistics in accounting
        // Last entry is for overhead, count does not change so on first resize this initializes vector to 0
        tables_.accounting().devEvalLoadCalls.resize(nDev+1, 0);
        tables_.accounting().devEvalLoadTimes.resize(nDev+1, 0);
        // Measure overhead
        auto td0 = Accounting::wclk();
        tables_.accounting().devEvalLoadTimes.back() += Accounting::wclkDelta(td0);
        tables_.accounting().devEvalLoadCalls.back()++;
    }
    
    // Sweep through partitioning in parallel (in ciromp.cpp, compiled with OpenMP)
    bool retval = evalPartitions(commons, evalSetup, usingErrorStack);

    // Merge thread data into data
    evalSetup->merge(commons);

    // Merge errors
    if (usingErrorStack) {
        for(int i=0; i<availableCpus; i++) {
            if (!evalSetup->wasThreadUsed(i)) {
                continue;
            }
            ErrorConsumer ec(threadErrorStack[i]);
            errors.merge(ec);
        }
    } else {
        for(int i=0; i<availableCpus; i++) {
            if (!evalSetup->wasThreadUsed(i)) {
                continue;
            }
            ErrorConsumer ec(threadStatus[i]);
            errors.merge(ec);
        }
    }

    // Merge per-thread device load statistics
    if constexpr(devacct) {
        for(decltype(availableCpus) i=0; i<availableCpus; i++) {
            if (!evalSetup->wasThreadUsed(i)) {
                continue;
            }
            auto origin = i*(nDev+1);
            for(size_t j=0; j<nDev+1; j++) {
                tables_.accounting().devEvalLoadCalls[j] += threadDevEvalLoadCalls[origin+j];
                tables_.accounting().devEvalLoadTimes[j] += threadDevEvalLoadTimes[origin+j];
            }
        }
    }

    // Time evaluation only
    tables_.accounting().acctNew.teval += Accounting::wclkDelta(tdEval);

    // Eval failed, exit
    if (!retval) {
        return false;
    }

    // Now do loading
    if (loadSetup) {
        auto tl0 = Accounting::wclk();
        bool first = true;
        for(auto& dev : devices) {
            // Skip first device (this is always the Hierarchical device)
            // Will save some time
            if (first) {
                first = false;
                continue;
            }
            auto* devPtr = dev.get();
            if (devPtr->instanceCount()==0)  {
                // Do nothing
            } else {
                if (!devPtr->evalAndLoad(*this, commons, nullptr, loadSetup, errors)) {
                    retval = false;
                    break;
                }
            }
        }
        tables_.accounting().acctNew.tload += Accounting::wclkDelta(tl0);
    }

    return retval;
}


AnnotatedSolution& Circuit::newStoredSolution(Id name) {
    AnnotatedSolution* ptr;
    auto it = solutionRepository.find(name);
    if (it==solutionRepository.cend()) {
        // Not there, create
        auto [it, inserted] = solutionRepository.insert({name, AnnotatedSolution()});
        it->second.clear();
        return it->second;
    }
    // Already there
    it->second.clear();
    return it->second;
}

AnnotatedSolution* Circuit::storedSolution(Id name) {
    AnnotatedSolution* ptr;
    auto it = solutionRepository.find({name});
    if (it==solutionRepository.cend()) {
        return nullptr;
    } else {
        return &(it->second);
    }
}

Id UnknownNameResolver::operator()(MatrixEntryIndex u) {
    return circuit.reprNode(u+1)->name();
}

void Circuit::dumpDevices(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    for(auto& it : devices) {
        os << pfx << it->name() << "\n";
    }
}

void Circuit::dumpModels(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    for(auto& it : modelMap) {
        os << pfx << it.first << " (device=" << it.second.get()->device()->name() << ")" << "\n";
    }
}

void Circuit::dumpVariables(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');

    os << pfx << "Circuit variables\n";
    variables.dump(indent+2, os);
}

void Circuit::dumpOptions(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    auto n = simOptions.parameterCount();
    for(decltype(n) i=0; i<n; i++) {
        auto name = simOptions.parameterName(i);
        Value v;
        auto ok = simOptions.getParameter(name, v);
        if (ok) {
            os << pfx << name << " = " << v << "\n";
        }
    }
}

static void dumpInstance(std::ostream& os, Instance* inst, int indent) {
    os << std::string(indent, ' ') << inst->name() << " (model=" << inst->model()->name() 
       << ", device=" << inst->model()->device()->name()<< ")" << "\n"; 
    if (inst->childModels()) {
        for(auto it=inst->childModels()->cbegin(); it!=inst->childModels()->cend(); ++it) {
            os << std::string(indent+2, ' ') << "model " << (*it)->name() 
               << " (device=" << (*it)->device()->name() << ")" << "\n"; 
        }
    }
    if (inst->childInstances()) {
        for(auto it=inst->childInstances()->cbegin(); it!=inst->childInstances()->cend(); ++it) {
            dumpInstance(os, *it, indent+2);
        }
    }
}

void Circuit::dumpHierarchy(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    for(auto toplevelInstance : toplevelInstances_) {
        dumpInstance(os, toplevelInstance, indent);
    }
}

void Circuit::dumpNodes(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    if (nodeMap.size()>0) {
        auto nnames = nodeOrder.size();
        for(decltype(nnames) i=0; i<nnames; i++) {
            os << pfx << std::to_string(i) << " : " << std::string(nodeOrder[i]->name()) << " ";
            if (nodeOrder[i]->maskedFlags(Node::Flags::NodeTypeMask) == Node::Flags::FlowNode) {
                os << "(flow) ";
            }
            if (nodeOrder[i]->checkFlags(Node::Flags::InternalDeviceNode)) {
                os << "(internal) ";
            }
            os << "\n";
        }
    }
}

void Circuit::dumpUnknowns(int indent, std::ostream& os) const {
    std::string pfx = std::string(indent, ' ');
    auto n = unknownCountExcludingGround;
    for(decltype(n) i=0; i<=n; i++) {
        os << pfx << i << " : " << reprNode(i)->name();
        os << " : residual #resistve=" << int(resistiveResidualContribCount[i]);
        os << " #reactive=" << int(reactiveResidualContribCount[i]);
        os << "\n";
    }
}

void Circuit::dumpSparsity(int indent, std::ostream& os) const {
    sparsityMap_.dump(indent, os);
}

void Circuit::dumpTolerances(int indent, CommonData& commons, std::ostream& os) const {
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
    auto n = unknownCountExcludingGround;
    for(decltype(n) i=1; i<=n; i++) {
        auto [u, ui, r, ri] = commons.getTolerances(i);
        os << pfx << i << " : " << reprNode(i)->name() << " :";
        os << " unknown " << std::string(u.id) << "/" << std::string(ui.id);
        os << ", residual " << std::string(r.id) << "/" << std::string(ri.id) << "\n";
        os << pfx << i << " :";
        os << "   abstol=" << tolToStr(u, 8) << " idt_abstol=" << tolToStr(ui, 8);
        os << " res_abstol=" << tolToStr(r, 8) << " res_idt_abstol=" << tolToStr(ri, 8);
        os << "\n";
    }
}

void Circuit::dumpDeviceCounts(int indent, std::ostream& os) const {
    auto nDev = deviceCount();
    std::string pfx = std::string(indent, ' ');
    os << pfx << "Node count:    " << nodeCount() << "\n";
    os << pfx << "Unknown count: " << unknownCount() << "\n";
    os << pfx << "Devices:\n";
    for(decltype(nDev) id=0; id<nDev; id++) {
        auto dev = devices[id].get();
        auto nMod = dev->modelCount();
        auto nDevInst = dev->instanceCount();
        if (nMod==0 && nDevInst==0) {
            continue;
        }
        os << pfx << "  " << std::string(dev->name()) << ": " << nMod << " model(s), " << nDevInst << " instance(s)\n";
        for(decltype(nMod) im=0; im<nMod; im++) {
            auto mod = dev->models()[im];
            os << pfx << "    " << std::string(mod->name()) << ": " << mod->instanceCount() << " instance(s)\n";
        }
    }
}

}
