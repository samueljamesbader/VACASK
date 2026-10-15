#include <filesystem>
#include "processutils.h"
#include "simulator.h"
#include "openvafcomp.h"
#include "common.h"

namespace NAMESPACE {

// loadDirectiveCanonicalPath is the canonical path to the file with the load directive
// fileName is the name of file from the load directive
// canonicalPath is the canonical path of the found file
// customArgs are appended after the platform arguments
// outputCanonicalPath is the canonical path of the output file
// 
// if extension is .va
//   look for .osdi in the current directory
//   if found
//     if .osdi file is older than .va file or
//        custom arguments are given and .osdi file is older than the file with the load directive
//       compile, store in the same directory
//   else
//     compile, store in the same directory
std::tuple<bool, bool> OpenvafCompiler::compile(const std::string& loadDirectiveCanonicalPath, const std::string& fileName, const std::string& canonicalPath, const std::vector<std::string>& customArgs, std::string& outputCanonicalPath, Status& s) {
    auto extension = std::filesystem::path(fileName).extension();
    if (extension==".va" || extension==".VA") {
        // Found a .va file, see if we need to compile it
        // Look for .osdi file in the same directory
        auto pVa = std::filesystem::path(canonicalPath);
        
        // Directory of .va file
        auto pVaDir = pVa.parent_path();
        
        // va file and osdi file name
        auto vaFile = pVa.filename();
        auto osdiFile = pVa.filename();
        osdiFile.replace_extension(".osdi");
        
        decltype(pVaDir) outputPath;

        // Current directory
        auto cwd = std::filesystem::current_path();

        // Store .osdi file in the same directory as .va file
        // outputPath = pVaDir;
        // Store .osdi file in the current directory
        outputPath = cwd;
        
        // Full path to .osdi file
        outputPath /= osdiFile;
        
        // Switch to .va file directory 
        // (in case it includes stuff from the same directory)
        std::filesystem::current_path(pVaDir);

        // Do we need to compile 
        bool compile = false;
        if (!std::filesystem::exists(outputPath)) {
            compile = true;
        } else { 
            auto vaModificationTime = std::filesystem::last_write_time(vaFile);
            auto osdiModificationTime = std::filesystem::last_write_time(outputPath);
            if (vaModificationTime>osdiModificationTime) {
                compile = true;
            }
            // Custom arguments may have changed with the file containing the load directive
            if (customArgs.size()>0 && loadDirectiveCanonicalPath.size()>0 &&
                std::filesystem::last_write_time(loadDirectiveCanonicalPath)>osdiModificationTime) {
                compile = true;
            }
        }

        // Compile
        if (compile) {
            if (Simulator::fileDebug()) {
                Simulator::dbg() << "Compiling file '" << pVa.string() << "'.\n";
            }
            std::vector<std::string> args;
            if (compilerArgs.has_value()) {
                args = *compilerArgs;
            }
            args.insert(args.end(), customArgs.begin(), customArgs.end());
            args.push_back("-o");
            args.push_back(std::move(outputPath.string()));
            args.push_back(std::move(vaFile.string()));
            auto [ok, out, err] = runProcess(compiler.has_value() ? *compiler : defaultOpenVafBinaryName(), args, nullptr, nullptr, true, Simulator::fileDebug(), s);
            if (!ok) {
                // Failure, error
                s.extend("Failed to compile file '"+vaFile.string()+"'.");
                s.extend(err);
                // Restore current directory
                std::filesystem::current_path(cwd);
                return std::make_tuple(false, false);
            }
        }

        // Set canonical path of .osdi file
        outputCanonicalPath = std::filesystem::weakly_canonical(outputPath).string();

        std::filesystem::current_path(cwd);

        return std::make_tuple(true, true);
    }
    // Unsupported extension, do nothing
    return std::make_tuple(true, false);
}

}
