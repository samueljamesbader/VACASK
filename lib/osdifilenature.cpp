#include <limits>
#include <cstring>
#include <functional>
#include "osdifile.h"

namespace NAMESPACE {

void OsdiFile::processNaturesAndDisciplines() {
    size_t i, j;
    OsdiAttribute* at;
    auto inf = std::numeric_limits<double>::infinity();

    // Valid natures table index
    auto valid = [this](uint32_t ndx) -> bool { return ndx<naturesCount; };

    // Collect given abstols, hidden natures hold discipline overrides
    natureAbstol.resize(naturesCount);
    std::fill(natureAbstol.begin(), natureAbstol.end(), inf);
    for(i=0; i<naturesCount; i++) {
        auto nature = natures + i;
        if (!attributes) {
            break;
        }
        at = attributes + nature->attr_start;
        for(j=0; j<nature->num_attr; j++) {
            if (!strcmp(at[j].name, "abstol")) {
                if (at[j].value_type==ATTR_TYPE_REAL) {
                    natureAbstol[i] = at[j].value.real;
                    break;
                } else if (at[j].value_type==ATTR_TYPE_INT) {
                    natureAbstol[i] = at[j].value.integer;
                    break;
                }
            }
        }
    }

    // Inherit abstol from parent chain, chain length is bounded to guard against cycles
    std::vector<double> givenAbstol = natureAbstol;
    for(i=0; i<naturesCount; i++) {
        uint32_t ndx = i;
        for(size_t steps=0; std::isinf(givenAbstol[ndx]) && steps<naturesCount; steps++) {
            ndx = natures[ndx].parent;
            if (!valid(ndx)) {
                break;
            }
        }
        if (valid(ndx)) {
            natureAbstol[i] = givenAbstol[ndx];
        }
    }

    // Resolve idt natures
    // - given idt is used
    // - base nature without idt is its own idt nature
    // - otherwise the parent's resolved idt is inherited,
    //   unless it is the parent itself, then the nature is its own idt nature
    enum State : char { Unresolved, InProgress, Resolved };
    std::vector<State> state(naturesCount, Unresolved);
    std::vector<uint32_t> idtNdx(naturesCount, UINT32_MAX);
    std::function<uint32_t(uint32_t)> resolveIdt = [&](uint32_t ndx) -> uint32_t {
        if (state[ndx]==Resolved) {
            return idtNdx[ndx];
        }
        state[ndx] = InProgress;
        auto nat = natures + ndx;
        uint32_t result = ndx;
        if (valid(nat->idt)) {
            result = nat->idt;
        } else if (valid(nat->parent) && state[nat->parent]!=InProgress) {
            auto parentIdt = resolveIdt(nat->parent);
            result = parentIdt==nat->parent ? ndx : parentIdt;
        }
        idtNdx[ndx] = result;
        state[ndx] = Resolved;
        return result;
    };

    natureIdtId.resize(naturesCount);
    natureIdtAbstol.resize(naturesCount);
    for(i=0; i<naturesCount; i++) {
        auto idt = resolveIdt(i);
        natureIdtId[i] = natureId[idt];
        natureIdtAbstol[i] = natureAbstol[idt];
    }
}

}
