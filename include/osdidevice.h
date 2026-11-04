#ifndef __OSDIDEVICE_DEFINED
#define __OSDIDEVICE_DEFINED

#include <iterator>
#include <vector>
#include <unordered_map>
#include <type_traits>
#include "osdi.h"
#include "status.h"
#include "osdifile.h"
#include "value.h"
#include "devbase.h"
#include "common.h"


namespace NAMESPACE {

template<class T> T getDataPtr(void *objPtr, size_t offset) {
    return reinterpret_cast<T>( static_cast<char*>(objPtr)+offset);
}

class Circuit;

class OsdiModel;
class OsdiInstance;

class OsdiDevice : public Device {
public:
    friend class OsdiModel;

    enum class Error {
        OK,
        Range,
        NotFound, 
        NotModel, 
        NotInstance, 
        BadType
    };

    OsdiDevice(OsdiFile* of, int descriptorIndex, Id asName=Id::none, Loc location=Loc::bad, Status& s=Status::ignore);
    
    OsdiDevice           (const OsdiDevice&)  = delete;
    OsdiDevice           (      OsdiDevice&&) = default;
    OsdiDevice& operator=(const OsdiDevice&)  = delete;
    OsdiDevice& operator=(      OsdiDevice&&) = default;

    bool operator==(const Device& other) const & override; 
    Id name() const { return name_; };
    std::tuple<bool, bool, bool> setup(Circuit& circuit, CommonData& commons, bool force, bool forceHiddenState, DeviceRequests* devReq, Status& s=Status::ignore) override;
    bool setStaticTolerances(Circuit& circuit, CommonData& commons, Status& s=Status::ignore) override;
    bool collapseNodes(Circuit& circuit, Status& s=Status::ignore) override;
    bool populateStructures(Circuit& circuit, Status& s=Status::ignore) override;
    bool bind(
        Circuit& circuit, 
        CSCMatrixAccess* matResist, Component compResist, const std::optional<MatrixEntryPosition>& mepResist, 
        CSCMatrixAccess* matReact, Component compReact, const std::optional<MatrixEntryPosition>& mepReact, 
        DelayLines* delayLines, 
        ErrorConsumer& ec
    ) override;
    virtual bool evalAndLoad(Circuit& circuit, CommonData& commons, EvalSetup* evalSetup, LoadSetup* loadSetup, ErrorConsumer& errors, Device::EvalPtr from=Device::EvalPtr::begin, Device::EvalPtr to=Device::EvalPtr::end) override;
    std::tuple<bool, double, Int> accept(Circuit& circuit, double time, double dt) override;
    bool reset(Circuit& circuit, CommonData& commons, DeviceRequests* devReq, Status& s=Status::ignore) override;
    Model* createModel(Circuit& circuit, Instance* parentInstance, RpnEvaluator& evaluator, const PTModel& parsedModel, Status& s=Status::ignore) override;
    void dump(int indent, std::ostream& os) const override;

    // Osdi descriptor
    OsdiDescriptor* descriptor() { return descriptor_; };
    const OsdiDescriptor* descriptor() const { return descriptor_; };

    // Osdi file and device index
    const OsdiFile* file() const { return osdiFile; };
    OsdiFile::OsdiDeviceIndex deviceIndex() const { return index_; };
    
    // Parameter kind
    bool isInstanceParameter(OsdiFile::OsdiParameterId osdiId) const {
        return (descriptor_->param_opvar[osdiId].flags & PARA_KIND_MASK)==PARA_KIND_INST;
    };
    bool isModelParameter(OsdiFile::OsdiParameterId osdiId) const {
        // All parameters that are not output variables can be model parameters
        return (descriptor_->param_opvar[osdiId].flags & PARA_KIND_MASK)!=PARA_KIND_OPVAR;
    };
    bool isOutvar(OsdiFile::OsdiParameterId osdiId) const {
        return (descriptor_->param_opvar[osdiId].flags & PARA_KIND_MASK)==PARA_KIND_OPVAR;
    };

    // Parameter type (in form of Value::Type)
    Value::Type parameterType(OsdiFile::OsdiParameterId osdiId) const {
        return file()->parameterType(index_, osdiId);
    };

    // Translators
    // Id (name) -> simulator id of parameter
    std::tuple<ParameterIndex, bool> instanceParameterIndex(Id name) const {
        return osdiFile->instanceParameterIndex(index_, name);
    };
    std::tuple<ParameterIndex, bool> modelParameterIndex(Id name) const {
        return osdiFile->modelParameterIndex(index_, name);
    };
    std::tuple<ParameterIndex, bool> outvarIndex(Id name) const {
        return osdiFile->outvarIndex(index_, name);
    };
    // Number of parameters/output variables
    ParameterIndex instanceParameterCount() const { 
        return osdiFile->instanceParameterCount(index_); 
    };
    ParameterIndex modelParameterCount() const { 
        return osdiFile->modelParameterCount(index_); 
    };
    ParameterIndex outvarCount() const { 
        return osdiFile->outvarCount(index_); 
    };
    // Number of osdi parameters+output variables
    OsdiFile::OsdiParameterId osdiIdCount() const {
        return osdiFile->osdiIdCount(index_);
    };
    // Simulator id of parameter/output variable -> primary name
    Id instanceParameterName(ParameterIndex ndx) const {
        return osdiFile->instanceParameterName(index_, ndx);
    };
    Id modelParameterName(ParameterIndex ndx) const {
        return osdiFile->modelParameterName(index_, ndx);
    };
    Id outvarName(ParameterIndex ndx) const {
        return osdiFile->outvarName(index_, ndx);
    };
    // Osdi parameter id
    std::tuple<OsdiFile::OsdiParameterId, bool> osdiParameterId(Id name) const {
        return osdiFile->osdiParameterId(index_, name);
    }; 
    OsdiFile::OsdiParameterId instanceOsdiParameterId(ParameterIndex ndx) const {
        return osdiFile->instanceOsdiParameterId(index_, ndx);
    }; 
    OsdiFile::OsdiParameterId modelOsdiParameterId(ParameterIndex ndx) const {
        return osdiFile->modelOsdiParameterId(index_, ndx);
    }; 
    OsdiFile::OsdiParameterId outvarOsdiParameterId(ParameterIndex ndx) const {
        return osdiFile->outvarOsdiParameterId(index_, ndx);
    }; 
    // Osdi parameter id -> primary name
    Id parameterName(OsdiFile::OsdiParameterId osdiId) const {
        return osdiFile->outvarName(index_, osdiId);
    };

    // Terminal and node api
    TerminalIndex staticNodeCount() const { 
        return osdiFile->staticNodeCount(index_); 
    };
    TerminalIndex terminalCount() const { 
        return osdiFile->terminalCount(index_); 
    };
    std::tuple<TerminalIndex, bool> nodeIndex(Id name) const { 
        return osdiFile->nodeIndex(index_, name); 
    };
    inline Id nodeName(TerminalIndex ndx) const { 
        return osdiFile->nodeName(index_, ndx); 
    };

    // Number of noise sources
    inline ParameterIndex noiseSourceCount() const { return osdiFile->noiseSourceCount(index_); };

    // Number of unique noise sources
    inline ParameterIndex uniqueNoiseSourceCount() const { return osdiFile->uniqueNoiseSourceCount(index_); };

    // Number of noise sources with a modulation function (i.e. not Table-type)
    inline ParameterIndex modulatedNoiseSourceCount() const { return osdiFile->modulatedNoiseSourceCount(index_); };

    // Noise source name
    inline Id noiseSourceName(ParameterIndex ndx) const { return osdiFile->noiseSourceName(index_, ndx); }; 

    // Unique noise source index from noise source index
    inline size_t uniqueNoiseSourceIndex(ParameterIndex ndx) const { return osdiFile->uniqueNoiseSourceIndex(index_, ndx); }; 

    // Noise source index
    inline std::tuple<ParameterIndex, bool> uniqueNoiseSourceIndex(Id name) const { return osdiFile->uniqueNoiseSourceIndex(index_, name); };

    // Access to nonzero entry indices
    auto& nonzeroResistiveResiduals() { return osdiFile->nonzeroResistiveResiduals(index_); };
    auto& nonzeroReactiveResiduals() { return osdiFile->nonzeroReactiveResiduals(index_); };
    auto& nonzeroResistiveJacobianEntries() { return osdiFile->nonzeroResistiveJacobianEntries(index_); };
    auto& nonzeroReactiveJacobianEntries() { return osdiFile->nonzeroReactiveJacobianEntries(index_); };

    // Noise source node indices
    inline std::tuple<OsdiFile::OsdiNodeIndex, OsdiFile::OsdiNodeIndex> noiseExcitation(ParameterIndex ndx) const {
        return osdiFile->noiseExcitation(index_, ndx);
    };

    // Noise source type
    inline NoiseType noiseSourceType(ParameterIndex ndx) const { return osdiFile->noiseSourceType(index_, ndx); }; 

    // Absdelay information
    inline size_t absdelayCount() const { return osdiFile->absdelayCount(index_); };
    inline const OsdiAbsDelay* absdelays() const { return osdiFile->absdelays(index_); };

    // Transition information
    inline size_t transitionCount() const { return osdiFile->transitionCount(index_); };
    inline const OsdiTransition* transitions() const { return osdiFile->transitions(index_); };
    inline uint32_t discontinuityOffset() const { return osdiFile->discontinuityOffset(index_); };

    // Hidden state
    inline bool hasHiddenState() const { return osdiFile->hasHiddenState(index_); };

    // Uses final_step
    inline bool hasFinalStep() const { return osdiFile->hasFinalStep(index_); };

    // Gated initial_step/final_step events
    inline bool hasGatedGlobalEvents() const { return osdiFile->hasGatedGlobalEvents(index_); };
    
    // Parameter cleanup (called in instance and model destructor)
    bool freeValues(void* coreMod, void* coreInst);
    
    // Parameter access
    bool readParameter(OsdiFile::OsdiParameterId osdiId, void* coreMod, void* coreInst, Value& v, Status& s=Status::ignore) const;
    std::tuple<bool,bool> writeParameter(OsdiFile::OsdiParameterId osdiId, void* coreMod, void* coreInst, const Value& v, Status& s=Status::ignore);
    template<typename T> const T* parameterPtr(OsdiFile::OsdiParameterId osdiId, const void* coreMod, const void* coreInst) const;
    // Return value: ok, parameter given
    std::tuple<bool, bool> parameterGiven(OsdiFile::OsdiParameterId osdiId, void* coreMod, void* coreInst, Status& s=Status::ignore) const;

    // Null-terminated $simparam name tables, callers size the value arrays from them
    static constexpr const char* simParamNames[] = {
        "iniLim",
        "gmin", // minimum conductance to place in parallel with nonlinear branches (simulator gmin)
        "gdev", // extra conductance in parallel with nonlinear branches during homotopy
        "tnom",
        "minr",
        "scale",
        "iteration",
        "simulatorVersion",
        "simulatorSubversion",
        "sourceScaleFactor",
        "reltol",
        "vntol",
        "abstol",
        "chgtol",
        "fluxtol",
        nullptr
        // TODO: According to VAMS LRM table 9-27 the following are missing
        //   imax
        //   imelt
        //   shrink
        //   timeUnit
        //   timePrecision
    };
    static constexpr const char* simStrParamNames[] = {
        "analysis_name",
        "analysis_type",
        "cwd",
        nullptr
        // TODO: According to VAMS LRM table 9-28 the following are missing
        //   module
        //   instance
        //   path
    };
    static constexpr size_t numSimParas = std::size(simParamNames);
    static constexpr size_t numSimStrParas = std::size(simStrParamNames);
    static void populateSimParas(OsdiSimParas& sp, const SimulatorOptions& opt, const CommonData& internals, double* dblArray, char** chrPtrArray);
    static void updateSimInfo(OsdiSimInfo& simInfo, EvalSetup& evalSetup);
    
    bool processInitInfo(Circuit& circuit, OsdiInitInfo& initInfo, const char* typeString, Id name, DeviceRequests* devReq, Status& s=Status::ignore) const;

    OsdiFile::OsdiCollapsedNodesIndex collapsedNodesPatternSize() const { return descriptor_->num_collapsible; };
    OsdiFile::JacobianEntryIndex jacobianEntriesCount() const { return descriptor_->num_jacobian_entries; }; 
    const OsdiJacobianEntry& jacobianEntry(OsdiFile::JacobianEntryIndex ndx) const {
        return descriptor_->jacobian_entries[ndx];
    };
    OsdiFile::OsdiStateCount internalStateCount() const { return descriptor_->num_states; };
    std::tuple<NatureTolerance, NatureTolerance, NatureTolerance, NatureTolerance> tolerances(NodeIndex i) { return osdiFile->tolerances(index_, i); }; 
    
private:
    OsdiFile* osdiFile;
    OsdiFile::OsdiDeviceIndex index_;
    OsdiDescriptor* descriptor_;

    // Offsets (one per cache line) of instance core data read by load, used for prefetching
    std::vector<uint32_t> loadPrefetchOffsets_;
    void buildLoadPrefetchOffsets();
};


// Template implementation

// Can only read parameter via pointer, writing is not allowed
template<typename T> const T* OsdiDevice::parameterPtr(OsdiFile::OsdiParameterId osdiId, const void* coreMod, const void* coreInst) const {
    // Check index
    if (osdiId>=osdiIdCount()) {
        return nullptr;
    }

    // Check kind
    if (!coreInst && !isModelParameter(osdiId)) {
        return nullptr;
    }

    if (coreInst && !(isInstanceParameter(osdiId) || isOutvar(osdiId))) {
        return nullptr;
    }

    auto t = parameterType(osdiId);
    // Check compatibility with requested pointer
    bool bad = false;
    if constexpr(std::is_same<T,int>::value) {
        bad = (t!=Value::Type::Int);
    } else if constexpr(std::is_same<T,double>::value) {
        bad = (t!=Value::Type::Real);
    } else {
        bad = true;
    }
    if (bad) {
        return nullptr;
    }

    OsdiFile::OsdiFlags flags = ACCESS_FLAG_READ;
    if (coreInst) {
        flags |= ACCESS_FLAG_INSTANCE;
    }
    return (T*)(descriptor_->access(const_cast<void*>(coreInst), const_cast<void*>(coreMod), osdiId, flags));
}

}

#endif
