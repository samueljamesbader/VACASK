#ifndef __HOMOTOPY_DEFINED
#define __HOMOTOPY_DEFINED

#include <string>
#include "circuit.h"
#include "core.h"
#include "common.h"

namespace NAMESPACE {

// TODO: Bypass can cause problems with homotopy because small steps taken by homotopy
//       can be mistaken for instances converging and consequently being bypassed. 
//       This can lead to homotopy failure. 

class Homotopy {
public:
    Homotopy(Circuit& circuit, AnalysisCore& core)
        : circuit(circuit), core(core) {};

    Homotopy           (const Homotopy&)  = delete;
    Homotopy           (      Homotopy&&) = delete;
    Homotopy& operator=(const Homotopy&)  = delete;
    Homotopy& operator=(      Homotopy&&) = delete;

    // Need this because we are going to hold derived objects via a base pointer
    virtual ~Homotopy() = default;

    // Run homotopy, pushing any failure onto errors
    // Return value: coverged, abort, finish, stop (finish and stop collected from all solver runs)
    virtual std::tuple<bool, bool, bool, bool> run(ErrorConsumer& errors) { return std::make_tuple(false, false, false, false); };
    
    // Format progress message
    virtual std::string formatProgress() const { return "Unknown homotopy"; };

    // Number of steps performed 
    Int stepCount() const { return itCount; };

    static Id gdev;
    static Id gshunt;
    static Id spice3Gmin;
    static Id src;
    static Id spice3Src;

protected:
    // Run core solver, collect finish and stop requests
    // Return value: converged, abort
    std::tuple<bool, bool> runSolver(bool continuePrevious, ErrorConsumer& errors) {
        auto [converged, abort, finish, stop] = core.runSolver(continuePrevious, errors);
        finish_ |= finish;
        stop_ |= stop;
        return std::make_tuple(converged, abort);
    };

    Circuit& circuit;
    AnalysisCore& core;
    Int itCount;
    bool finish_ {false};
    bool stop_ {false};
};

}

#endif