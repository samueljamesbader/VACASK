#include "hmtpsrc.h"
#include "core.h"
#include "circuit.h"
#include "comdata.h"
#include "parseroutput.h"
#include "errorstack.h"
#include "common.h"
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using namespace sim;

namespace {

bool ok = true;

void check(bool cond, const std::string& what) {
    std::cout << "  " << (cond ? "ok   " : "FAIL ") << what << "\n";
    ok = ok && cond;
}

bool near(double a, double b) {
    return std::abs(a-b) <= 1e-9;
}

struct Step {
    bool converged;
    bool leave;
    Int iterations;
};

// A failed trial corrupts the single state value, so restoreState() must undo it.
class FakeAnalysisCore : public AnalysisCore {
public:
    static constexpr double corrupt = -999.0;

    FakeAnalysisCore(OutputDescriptorResolver& resolver, Circuit& circuit, CommonData& commons,
                     std::vector<Step> script, Int itLimit)
        : AnalysisCore(resolver, circuit, commons), steps(std::move(script)), limit(itLimit) {}

    std::tuple<bool, bool, bool, bool> runSolver(bool continuePrevious, ErrorConsumer& errors) override {
        (void)errors;
        srcFactor.push_back(commonData().sourcescalefactor);
        gshunt.push_back(commonData().gshunt);
        continuation.push_back(continuePrevious);
        forcedBypass.push_back(commonData().requestForcedBypass);
        entryState.push_back(stateValue);

        if (srcFactor.size() > steps.size()) {
            // Script ran out: record it and leave so the loop cannot spin.
            scriptExhausted = true;
            lastIterations = limit;
            stateValue = corrupt;
            return std::make_tuple(false, true, false, false);
        }
        const Step& step = steps[srcFactor.size()-1];
        lastIterations = step.iterations;
        if (step.converged) {
            stateValue = commonData().sourcescalefactor;
        } else {
            stateValue = corrupt;
            sawCorrupt = true;
        }
        return std::make_tuple(step.converged, step.leave, false, false);
    }

    Int iterations() const override { return lastIterations; }

    Int iterationLimit(bool continuePrevious) const override {
        (void)continuePrevious;
        return limit;
    }

    bool storeState(size_t ndx, bool storeDetails=true) override {
        (void)ndx;
        (void)storeDetails;
        storeCount++;
        storedState = stateValue;
        return true;
    }

    bool restoreState(size_t ndx) override {
        (void)ndx;
        restoreCount++;
        stateValue = storedState;
        return true;
    }

    void deallocateStateStorage(size_t n=0) override {
        deallocateCount++;
        AnalysisCore::deallocateStateStorage(n);
    }

    std::vector<double> srcFactor;
    std::vector<double> gshunt;
    std::vector<bool> continuation;
    std::vector<bool> forcedBypass;
    std::vector<double> entryState;
    int storeCount = 0;
    int restoreCount = 0;
    int deallocateCount = 0;
    bool scriptExhausted = false;
    bool sawCorrupt = false;

private:
    std::vector<Step> steps;
    Int limit;
    Int lastIterations = 0;
    double stateValue = 0.0;
    double storedState = 0.0;
};

struct Fixture {
    ParserTables tables;
    Status status;
    std::unique_ptr<Circuit> circuit;
    OutputDescriptorResolver resolver;

    Fixture() {
        tables.setTitle("Source stepping clipping fixture");
        tables.defaultGround();
        circuit = std::make_unique<Circuit>(tables, nullptr, status);
    }

    bool ready() const { return circuit && circuit->isValid(); }
};

struct Scenario {
    static constexpr Int limit = 100;

    Fixture fx;
    std::unique_ptr<CommonData> commons;
    std::unique_ptr<FakeAnalysisCore> core;
    bool converged = false;
    bool leave = false;
    ErrorConsumer errors;

    Scenario(Real srcstep, Real srcscale, Real minsrcstep, Int srcsteps, std::vector<Step> script)
        : core(nullptr) {
        if (fx.ready()) {
            setOption("homotopy_srcstep", Value(srcstep));
            setOption("homotopy_srcscale", Value(srcscale));
            setOption("homotopy_minsrcstep", Value(minsrcstep));
            setOption("homotopy_srcsteps", Value(srcsteps));
            setOption("nr_contbypass", Value(Int(1)));
            setOption("homotopy_debug", Value(Int(0)));
            commons = std::make_unique<CommonData>();
            commons->fromOptions(fx.circuit->simulatorOptions().core());
            core = std::make_unique<FakeAnalysisCore>(fx.resolver, *fx.circuit, *commons, std::move(script), limit);
        }
    }

    bool ready() const { return core && commons; }

    void setOption(const char* name, const Value& v) {
        auto [setOk, changed] = fx.circuit->setOption(name, v);
        (void)changed;
        if (!setOk) {
            check(false, std::string("option '")+name+"' set");
        }
    }

    void run() {
        SourceStepping homotopy(*fx.circuit, *core);
        std::tie(converged, leave, std::ignore, std::ignore) = homotopy.run(errors);
    }
};

void checkStorageCleaned(Scenario& s, const std::string& what) {
    check(s.core->deallocateCount==1, what+": state storage deallocated once");
    check(s.core->stateStorageSize()==0, what+": state slots released");
    check(near(s.commons->sourcescalefactor, 1.0), what+": source factor restored to 1.0");
}

void testInitialFailureWithDefaultAlternatives() {
    std::cout << "== initial failure with default alternatives ==\n";
    Scenario s(0.5, 3.0, 1e-7, 100, {
        {false, false, 1},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    check(s.core->srcFactor==std::vector<double>{0.0}, "only the initial zero-source solve runs");
    check(!s.converged && !s.leave, "initial failure reports no convergence without abort");
    check(s.core->storeCount==0, "no failed solution stored");
    check(s.core->restoreCount==0, "no accepted state to restore");
    check(s.core->continuation==std::vector<bool>{false}, "initial solve has no continuation");
    checkStorageCleaned(s, "initial failure");
    check(!s.core->scriptExhausted, "initial failure does not attempt another solve");
}

void testTemporaryAlternatives() {
    std::cout << "== temporary alternatives ==\n";
    Scenario s(0.5, 3.0, 1e-7, 100, {
        {false, false, 1},
        {true,  false, 50},
        {true,  false, 50},
        {true,  false, 50},
        {true,  false, 50},
        {true,  false, 50},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.setOption("homotopy_gminsteps", Value(Int(1)));
    s.setOption("homotopy_gminfactor", Value(2.0));
    s.setOption("homotopy_mingmin", Value(0.1));

    SourceStepping homotopy(*s.fx.circuit, *s.core, std::vector<Id>{Homotopy::src, Homotopy::spice3Gmin});
    std::tie(s.converged, s.leave, std::ignore, std::ignore) = homotopy.run(s.errors);

    check(s.core->srcFactor==std::vector<double>{0.0, 0.0, 0.0, 0.0, 0.5, 1.0},
          "fallback solves at zero source before source stepping resumes");
    if (s.core->gshunt.size()!=6) {
        check(false, "six solver calls");
        return;
    }
    check(near(s.core->gshunt[1], 0.2), "source alternative skipped before gmin fallback starts");
    check(near(s.core->gshunt[2], 0.1), "gmin fallback reaches its target");
    check(near(s.core->gshunt[3], 0.0), "gmin fallback retries with the original shunt");
    check(near(s.commons->gshunt, 0.0), "gmin fallback restores the original shunt");
    check(s.converged && !s.leave, "temporary alternatives allow convergence without abort");
    check(s.core->storeCount==3, "fallback solution and both source steps stored");
    check(s.core->restoreCount==0, "accepted fallback and source steps need no restore");
    check(s.core->continuation==std::vector<bool>{false, false, true, true, true, true},
          "fallback starts fresh and source stepping continues its solution");
    checkStorageCleaned(s, "temporary alternatives");
    check(!s.core->scriptExhausted, "script covered every fallback and source solve");
}

void testClippedEndpoint() {
    std::cout << "== clipped endpoint halving ==\n";
    Scenario s(0.82421875, 3.0, 1e-7, 100, {
        {true,  false, 50},
        {true,  false, 50},
        {false, false, 100},
        {true,  false, 50},
        {true,  false, 50},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    const auto& f = s.core->srcFactor;
    if (f.size()!=5) {
        check(false, "five solver calls");
        return;
    }
    check(f.size()==5, "five solver calls");
    check(near(f[0], 0.0), "initial solve at source factor 0");
    check(near(f[1], 0.82421875), "first step at the nominal 0.82421875");
    check(near(f[2], 1.0), "oversized step clipped to the 1.0 endpoint");
    check(near(f[3], 0.912109375), "retry after the failed endpoint is the midpoint 0.912109375");
    check(!near(f[3], 1.0), "retry does not repeat the failed 1.0 endpoint");
    check(near(f[4], 1.0), "final step at the 1.0 endpoint");
    check(s.converged && !s.leave, "run reports success without abort");

    check(s.core->storeCount==4, "four accepted points stored");
    check(s.core->restoreCount==1, "failed trial restored the last accepted state");
    check(s.core->sawCorrupt, "failed trial did corrupt the trial state");
    check(near(s.core->entryState[2], 0.82421875), "failed trial began from the accepted 0.82421875");
    check(near(s.core->entryState[3], 0.82421875), "retry began from the restored accepted state");
    checkStorageCleaned(s, "clipped endpoint");

    check(s.core->continuation==std::vector<bool>{false, true, true, true, true},
          "continuation enabled after the initial solve");
    check(s.core->forcedBypass==std::vector<bool>{false, true, true, false, true},
          "forced bypass tracks the previous convergence");
    check(!s.core->scriptExhausted, "script covered every solver call");
}

void testNearOneGrowth() {
    std::cout << "== near-1 growth and failed endpoint ==\n";
    constexpr double k99 = 0.99;
    Scenario s(k99, 100.0, 1e-7, 100, {
        {true,  false, 10},
        {true,  false, 10},
        {false, false, 100},
        {true,  false, 10},
        {true,  false, 50},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    const auto& f = s.core->srcFactor;
    if (f.size()!=5) {
        check(false, "five solver calls");
        return;
    }
    check(f.size()==5, "five solver calls");
    check(near(f[1], k99), "first step at the 0.99 initial step");
    check(near(f[2], 1.0), "grown nominal step clipped to the 1.0 endpoint");
    check(near(f[3], k99+(1.0-k99)*0.5), "retry after the failed endpoint is the 0.995 midpoint");
    check(!near(f[3], 1.0), "retry does not repeat the failed 1.0 endpoint");
    check(near(f[4], 1.0), "the later endpoint trial after the accepted midpoint succeeds");
    check(s.converged && !s.leave, "run reports success without abort");

    check(s.core->storeCount==4, "four accepted points stored");
    check(s.core->restoreCount==1, "failed endpoint restored the accepted 0.99 state");
    check(near(s.core->entryState[3], k99), "retry began from the restored accepted state");
    checkStorageCleaned(s, "near-1 growth");
    check(!s.core->scriptExhausted, "script covered every solver call");
}

void testUnclippedFailure() {
    std::cout << "== unclipped failure ==\n";
    Scenario s(0.2, 3.0, 1e-7, 100, {
        {true,  false, 50},
        {false, false, 100},
        {true,  false, 10},
        {true,  false, 10},
        {true,  false, 10},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    const auto& f = s.core->srcFactor;
    if (f.size()!=5) {
        check(false, "five solver calls");
        return;
    }
    check(f.size()==5, "five solver calls");
    check(near(f[1], 0.2), "step at 0.2 fails");
    check(near(f[2], 0.1), "retry is the halved 0.1 step, unchanged by the fix");
    check(near(f[3], 0.4), "next accepted step");
    check(near(f[4], 1.0), "final step at 1.0");
    check(s.converged && !s.leave, "run reports success without abort");

    check(s.core->storeCount==4, "four accepted points stored");
    check(s.core->restoreCount==1, "failed trial restored the last accepted state");
    check(s.core->sawCorrupt, "failed trial did corrupt the trial state");
    check(near(s.core->entryState[2], 0.0), "retry began from the restored accepted state");
    checkStorageCleaned(s, "unclipped failure");
    check(!s.core->scriptExhausted, "script covered every solver call");
}

void testLeave() {
    std::cout << "== solver leave ==\n";
    Scenario s(0.5, 3.0, 1e-7, 100, {
        {true,  false, 50},
        {true,  false, 50},
        {false, true,  10},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    check(s.core->srcFactor.size()==3, "no solver attempt after the leave");
    check(!s.converged && s.leave, "run reports abort");
    checkStorageCleaned(s, "leave");
    check(s.core->restoreCount==0, "leave does not restore (no accepted trial to undo)");
    check(!s.core->scriptExhausted, "script covered every solver call");
}

void testMinSrcStepGiveUp() {
    std::cout << "== minsrcstep give-up after clipping ==\n";
    Scenario s(0.82421875, 3.0, 0.1, 100, {
        {true,  false, 50},
        {true,  false, 50},
        {false, false, 100},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    check(s.core->srcFactor.size()==3, "gave up instead of retrying below minsrcstep");
    check(!s.converged && !s.leave, "run reports failure without abort");
    check(s.core->restoreCount==1, "failed trial restored the accepted state");
    checkStorageCleaned(s, "minsrcstep give-up");
    check(!s.core->scriptExhausted, "the give-up is not an exhausted script");
}

void testSrcStepsExhaustion() {
    std::cout << "== source step budget exhausted ==\n";
    Scenario s(0.82421875, 3.0, 1e-7, 2, {
        {true,  false, 50},
        {true,  false, 50},
        {false, false, 100},
    });
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    check(s.core->srcFactor.size()==3, "stopped when the step budget ran out");
    check(!s.converged && !s.leave, "run reports failure without abort");
    checkStorageCleaned(s, "step budget");
    check(!s.core->scriptExhausted, "script covered every solver call");
}

void testDisabled() {
    std::cout << "== source stepping disabled ==\n";
    Scenario s(0.5, 3.0, 1e-7, 0, {});
    if (!s.ready()) {
        check(false, "fixture ready");
        return;
    }
    s.run();

    check(s.core->srcFactor.empty(), "disabled source stepping never calls the solver");
    check(!s.converged && !s.leave, "run reports failure without abort");
    check(s.core->stateStorageSize()==0, "no state storage allocated");
    check(s.core->deallocateCount==0, "nothing to deallocate");
    check(!s.core->scriptExhausted, "script covered every solver call");
}

}

int main() {
    testInitialFailureWithDefaultAlternatives();
    testTemporaryAlternatives();
    testClippedEndpoint();
    testNearOneGrowth();
    testUnclippedFailure();
    testLeave();
    testMinSrcStepGiveUp();
    testSrcStepsExhaustion();
    testDisabled();

    std::cout << (ok ? "All SourceStepping tests OK\n" : "SourceStepping tests FAILED\n");
    return ok ? 0 : 1;
}
