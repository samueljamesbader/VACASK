#include "libplatform.h"
#include "filesystem.h"
#include "processutils.h"
#include "common.h"
#include <tuple>
#include <cstdlib>
#include <chrono>
#include <filesystem>

// OpenMP / OpenBLAS thread-count control. This is the only TU built with
// -fopenmp (plus the SuperLU_MT backend); keep these includes out of the header.
#ifdef OPENMP_ENABLED
#include <omp.h>
#endif
#include <cblas.h>

#ifdef SIMMACOS
#include <format>
#include <ctime>
#include <sstream>
#include <iomanip>
#endif

namespace NAMESPACE {

size_t splitString(const std::string& separator, const std::string s, std::vector<std::string>& stringVec) {
    // Empty string
    if (s.size()==0) {
        return 0;
    }

    // Go through string
    auto sepSize = separator.size();
    decltype(sepSize) start = 0;
    bool exit = false;
    size_t count = 0;
    do {
        auto pos = s.find(separator, start);
        decltype(pos) len;
        if (pos == std::string::npos) {
            exit = true;
            len = s.size() - start;
        } else {
            len = pos - start;
        }
        if (len>0) {
            stringVec.push_back(s.substr(start, len));
            count++;
        }
        start += len + separator.size();
    } while (!exit);

    return count;
}

const std::string& pathSeparator() {
    static const std::string separator =
#ifdef SIMWINDOWS
        ";";
#else
        ":";
#endif
    return separator;
}

static std::vector<std::string> initSystemPath() {
    std::vector<std::string> pathStrings;
    auto sysPath = std::getenv("PATH");
    if (sysPath)
        splitString(pathSeparator(), sysPath, pathStrings);
    return pathStrings;
}

const std::vector<std::string>& LibPlatform::systemPath() {
    static std::vector<std::string> path = initSystemPath();
    return path;
}

#ifdef SIMWINDOWS
void* alignedAlloc(size_t alignment, size_t size) {
    // MSVC does not have std::aligned_alloc()
    return _aligned_malloc(size, alignment);
}

void alignedFree(void* ptr) {
    _aligned_free(ptr);
}
#else
void* alignedAlloc(size_t alignment, size_t size) {
    // Make size a multiple of alignment
    // Assumes alignment is a power of 2
    auto aligned_size = (size + alignment - 1) & ~(alignment - 1);
    return std::aligned_alloc(alignment, aligned_size);
}

void alignedFree(void* ptr) {
    free(ptr);
}
#endif

// Resolving the venv symlink would launch the base interpreter.
static std::string absoluteNonCanonicalPath(const std::string& path) {
    try {
        return std::filesystem::absolute(path).string();
    } catch (std::filesystem::filesystem_error&) {
        return path;
    }
}

std::string findPythonExecutable() {
#ifdef SIMWINDOWS
    auto [found, pythonExecutable_] =  findFileInSystemPath("python.exe", false, false);
    if (found) {
        return absoluteNonCanonicalPath(pythonExecutable_);
    } else {
        return "";
    }
#else
    // Try python3
    auto [found, pythonExecutable_] =  findFileInSystemPath("python3", false, false);
    if (found) {
        return absoluteNonCanonicalPath(pythonExecutable_);
    } else {
        // Try python
        auto [found, pythonExecutable_] =  findFileInSystemPath("python", false, false);
        if (found) {
            return absoluteNonCanonicalPath(pythonExecutable_);
        } else {
            return "";
        }
    }
#endif
}

const char* defaultOpenVafBinaryName() {
#ifdef SIMWINDOWS
    static const char binary[] = "openvaf-r.exe"; 
#else
    static const char binary[] = "openvaf-r"; 
#endif
    return binary;
}

#ifndef SIMMACOS
std::string formattedTimestamp() {
    auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    auto localTime = std::chrono::zoned_time{std::chrono::current_zone(), now};
    return std::format("{:%a %b %e %H:%M:%S %Y}", localTime);
}
#else
std::string formattedTimestamp() {
    std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm localTime;
    localtime_r(&now, &localTime);
    std::ostringstream oss;
    oss << std::put_time(&localTime, "%a %b %e %H:%M:%S %Y");
    return oss.str();
}
#endif

int openmpCpuCount() {
#ifdef OPENMP_ENABLED
    return omp_get_max_threads();
#else
    return 1;
#endif
}

void setCpuCount(int n) {
#ifdef OPENMP_ENABLED
    omp_set_num_threads(n);
#endif
}

int cpuIndex() {
#ifdef OPENMP_ENABLED
    return omp_get_thread_num();
#else
    return -1;
#endif
}

void setBlasCpuCount(int n) {
#ifdef OPENMP_ENABLED
    // OpenMP OpenBLAS ignores openblas_set_num_threads() and follows omp_get_max_threads() of the calling thread.
    // Our parallel regions use explicit thread counts, so this setting only affects BLAS.
    omp_set_num_threads(n);
#endif
    openblas_set_num_threads(n);
}

int blasCpuCount() {
    return openblas_get_num_threads();
}

}
