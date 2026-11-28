#include "builder.hpp"
#include "paths.hpp"
#include <thread>
#include <mutex>
#include <atomic>
#include <iostream>
#include <fstream>
#include <unordered_set>
#include <algorithm>
#include "customCommand.hpp"

const std::map<osVer, std::vector<std::string>> compilerNames = {
	{osVer{osVer::x86_64, osVer::Linux}, {"x86_64-linux-gnu-g++"}},
	{osVer{osVer::x86_64, osVer::Windows}, {"x86_64-w64-mingw32-g++"}},
	{osVer{osVer::x86, osVer::Windows}, {"i686-w64-mingw32-g++"}},
};

const std::map<osVer, std::vector<std::string>> arNames = {
	{osVer{osVer::x86_64, osVer::Linux}, {"x86_64-linux-gnu-ar"}},
	{osVer{osVer::x86_64, osVer::Windows}, {"x86_64-w64-mingw32-ar"}},
	{osVer{osVer::x86, osVer::Windows}, {"i686-w64-mingw32-ar"}},
};

bool builder::checkCommand(const std::string& command){
	return system((command + "  > /dev/null 2>&1").c_str()) == 0;
}

std::optional<std::string> builder::determineBaseCompilerCMD(){
	if(compilerBaseCommand_memo)
		return *compilerBaseCommand_memo;

	std::string compiler;
	if(proj.os == osVer::hostOsVer()){//we can use the normal system compiler
		if(checkCommand("g++ --version")){
			compiler = "g++";
		}else if(checkCommand("clang++ --version")){
			compiler = "clang++";
		}else{
			std::cerr<<"Error: failed to detect c++ compiler"<<std::endl;
			return {};
		}
	}else{//we need to really make sure we know which compiler we're using
		if(!compilerNames.contains(proj.os)){
			std::cerr<<"Error: no known c++ compiler matches the requested OS/arch combo ("<<proj.os.createOsString()<<")"<<std::endl;
			return {};
		}
		auto compilers = compilerNames.at(proj.os);
		for(const auto& comp : compilers){
			if(checkCommand(comp + " --version")){
				compiler = comp;
				break;
			}
		}
		if(compiler.empty()){
			std::cerr<<"Error: failed to detect c++ compiler"<<std::endl;
			return {};
		}
	}

	if(checkCommand("ccache --print-version")){
		std::cout<<"Note: ccache found. Utilizing..."<<std::endl;
		compiler = "ccache " + compiler;
	}else{
		std::cout<<"Note: ccache not found.  It is highly recommended to utilize ccache for repeated compilations"<<std::endl;
	}

	compilerBaseCommand_memo = compiler;
	return compiler;
}

std::optional<std::string> builder::determineBaseARCMD(){
	if(ARBaseCommand_memo)
		return *ARBaseCommand_memo;

	std::string ar;
	if(proj.os == osVer::hostOsVer()){
		if(checkCommand("ar --version"))
			ar = "ar";
		else{
			std::cerr<<"Error: failed to detect ar"<<std::endl;
			return {};
		}
	}else{
		if(!arNames.contains(proj.os)){
			std::cerr<<"Error: no known ar matches the requested OS/arch combo ("<<proj.os.createOsString()<<")"<<std::endl;
			return {};
		}
		auto ars = arNames.at(proj.os);
		for(const auto& ar_try : ars){
			if(checkCommand(ar_try + " --version")){
				ar = ar_try;
				break;
			}
		}
		if(ar.empty()){
			std::cerr<<"Error: failed to detect ar"<<std::endl;
			return {};
		}
	}

	ARBaseCommand_memo = ar;
	return ar;
}

std::optional<std::string> builder::genCompileFlags(){
	if(compileFlags_memo)
		return *compileFlags_memo;

	std::string compileFlags;
	for(const auto& flag : proj.stdCompileOpts.compileFlags)
		compileFlags += " " + flag;

	for(const auto& flag : proj.extraCompileOpts.compileFlags)
		compileFlags += " " + flag;

	for(const auto& [dep, depProj] : deps.downloadedManifests){
		auto depPath = getTempPath("pkg") / dep;
		//add include paths
		if(std::filesystem::exists(depPath / "include"))//maybe eventually add more cases to detect src, src/include, idk
			compileFlags += " -I" + (depPath / "include").string();
		else
			compileFlags += " -I" + depPath.string();

		auto minimalDepProj = minimalProjectInfo(depProj, proj.mode == minimalProjectInfo::DEBUG, proj.os);
		const auto addCompileFlagIfRelevent = [&](const std::string& flag){
			if(flag.find("-I") != std::string::npos || flag.find("-D") != std::string::npos)
				compileFlags += " " + flag;
		};
		for(const auto& depCompileFlag : minimalDepProj.stdCompileOpts.compileFlags)
			addCompileFlagIfRelevent(depCompileFlag);
		for(const auto& depCompileFlag : minimalDepProj.extraCompileOpts.compileFlags)
			addCompileFlagIfRelevent(depCompileFlag);
	}

	if(proj.type == project::LIBRARY){
		compileFlags += " -fPIC";//make sure to add this if we're building a lib, as then we will be linking with -fPIC
	}

	compileFlags_memo = compileFlags;
	return compileFlags;
}

const std::vector<std::string>& builder::getAllSourceFiles(){
	if(sourceFiles_memo)
		return *sourceFiles_memo;
	
	sourceFiles_memo = proj.stdCompileOpts.sourceFiles;
	for(const auto& file : proj.extraCompileOpts.sourceFiles)
		sourceFiles_memo->push_back(file);

	return *sourceFiles_memo;
}

std::optional<std::string> builder::genLinkFlags(){
	if(linkFlags_memo)
		return *linkFlags_memo;

	std::string linkFlags = " -Wl,-rpath,'$ORIGIN'";
	for(const auto& flag : proj.stdCompileOpts.linkFlags){
		linkFlags += " " + flag;
		if(flag == "-static")
			isStatic = true;
	}

	for(const auto& flag : proj.extraCompileOpts.linkFlags){
		linkFlags += " " + flag;
		if(flag == "-static")
			isStatic = true;
	}


	//special case for windows executables - they should always be static by default
	//make sure to include stuff that would be shipped by default
	if(proj.os.type == osVer::Windows && proj.type == project::EXECUTABLE){
		linkFlags += " -static";
		isStatic = true;
	}

	//technically we need to worry about link order, but let's skip that for now
	for(const auto& [dep, depProj] : deps.downloadedManifests){
		auto depPath = getTempPath("pkg") / dep;

		auto minimalDepProj = minimalProjectInfo(depProj, proj.mode == minimalProjectInfo::DEBUG, proj.os);
		if(depProj.type == project::LIBRARY){
			linkFlags += " -L" + depPath.string();
			if(depProj.binName.starts_with("lib"))
				linkFlags += " -l" + depProj.binName.substr(3);
			else if(!depProj.binName.empty())
				linkFlags += " -l:" + (isStatic ? minimalDepProj.binName + ".a" : minimalDepProj.getTrueBinName());

			for(const auto& depLinkFlag : minimalDepProj.stdCompileOpts.linkFlags)
				linkFlags += " " + depLinkFlag;
			for(const auto& depLinkFlag : minimalDepProj.extraCompileOpts.linkFlags)
				linkFlags += " " + depLinkFlag;
		}
	}

	linkFlags_memo = linkFlags;
	return linkFlags;
}

std::optional<std::vector<builder::compileCommand>> builder::genCompileCommands(){
	auto findCompiler = determineBaseCompilerCMD();
	if(!findCompiler)
		return {};
	const std::string& compiler = *findCompiler;

	auto compileFlags = genCompileFlags();
	if(!compileFlags)
		return {};
	
	auto sourceFiles = getAllSourceFiles();

	auto src_path = getSrcPath();

	std::vector<compileCommand> compileCommands(sourceFiles.size());
	std::ranges::transform(sourceFiles, compileCommands.begin(), [&](const std::string& sourceFile){
		auto sourceFileBuildPath = src_path / sourceFile;
		return compileCommand{compiler + " " + sourceFileBuildPath.string() + *compileFlags + " -c -o " + sourceFileBuildPath.string() + ".o", sourceFileBuildPath.string()};
	});

	return compileCommands;
}

std::optional<std::string> builder::genLinkCommand(){
	auto compilerTry = determineBaseCompilerCMD();
	if(!compilerTry)
		return {};

	const std::string& compiler = *compilerTry;

	auto sourceFiles = getAllSourceFiles();

	auto src_path = getSrcPath();
	auto binPath = getBinPath();
	if(!std::filesystem::exists(binPath))
		std::filesystem::create_directories(binPath);

	auto compileFlagsTry = genCompileFlags();
	if(!compileFlagsTry)
		return {};
	const std::string& compileFlags = *compileFlagsTry;

	auto linkFlagsTry = genLinkFlags();
	if(!linkFlagsTry)
		return {};
	const std::string& linkFlags = *linkFlagsTry;

	std::string linkCommand = compiler;
	for(const auto& sourceFile : sourceFiles){
		auto sourceFileBuildPath = src_path / sourceFile;
		linkCommand += " " + sourceFileBuildPath.string() + ".o";
	}
	linkCommand += compileFlags;
	linkCommand += " -o " + (binPath / proj.getTrueBinName()).string();
	linkCommand += linkFlags;
	if(proj.type == project::LIBRARY){
		linkCommand += " -fPIC -shared";//make sure to actually build it as a shared lib
	}

	return linkCommand;
}

std::optional<std::string> builder::genARCommand(){
	auto findAR = determineBaseARCMD();
	if(!findAR)
		return {};
	const std::string& ar = *findAR;

	auto src_path = getSrcPath();
	std::filesystem::path binPath = getBinPath();

	std::string arCommand = ar + " rcs " + (binPath / (proj.binName + ".a")).string();
	for(const auto& sourceFile : getAllSourceFiles()){
		auto sourceFileBuildPath = src_path / sourceFile;
		arCommand += " " + sourceFileBuildPath.string() + ".o";
	}

	return arCommand;
}

std::filesystem::path builder::getSrcPath(bool generateIfMissing) const{
	auto buildPath = getTempPath("build");
	auto src_path = buildPath / "src";
	if(generateIfMissing && !std::filesystem::exists(src_path))
		std::filesystem::create_directories(src_path);
	return src_path;
}

std::filesystem::path builder::getBinPath(bool generateIfMissing) const{
	auto buildPath = getTempPath("build");
	auto src_path = getSrcPath(generateIfMissing);
	std::filesystem::path binPath = buildPath / "bin" / (proj.os.createOsString() + (proj.mode == minimalProjectInfo::DEBUG ? "-debug" : "-release"));
	if(generateIfMissing && !std::filesystem::exists(binPath))
		std::filesystem::create_directories(binPath);
	return binPath;
}

bool builder::build(){
	auto buildPath = getTempPath("build");
	if(proj.extraCompileOpts.externalBuildCommand){
		std::cout<<"External build set, so skipping normal build and running external build command"<<std::endl;
		for(const auto& cmd : *proj.extraCompileOpts.externalBuildCommand){
			std::cout<<"Command $ "<<substitutePathsIntoCommand(cmd, proj)<<std::endl;
			runCustomCommand(cmd, proj);
		}
		buildInfo lastBuildInfo{proj.os, proj.mode};
		lastBuildInfo.serializeToFile((buildPath / "lastBuildInfo.json").string());
		return true;
	}
	if(proj.stdCompileOpts.externalBuildCommand){
		std::cout<<"External build set, so skipping normal build and running external build command"<<std::endl;
		for(const auto& cmd : *proj.stdCompileOpts.externalBuildCommand){
			std::cout<<"Command $ "<<substitutePathsIntoCommand(cmd, proj)<<std::endl;
			runCustomCommand(cmd, proj);
		}
		buildInfo lastBuildInfo{proj.os, proj.mode};
		lastBuildInfo.serializeToFile((buildPath / "lastBuildInfo.json").string());
		return true;
	}

	auto src_path = buildPath / "src";
	if(!std::filesystem::exists(src_path))
		std::filesystem::create_directories(src_path);

	const auto& runInSrcPath = [&](const std::string& cmd){
		auto oldCWD = std::filesystem::current_path();
		std::filesystem::current_path(src_path);
		auto retVal = system(cmd.c_str());
		std::filesystem::current_path(oldCWD);
		return retVal;
	};

	const auto copyReleventFile = [&](const std::filesystem::path& file){
		auto relPath = std::filesystem::relative(file);
		auto relPathParentFolder = relPath.parent_path();
		std::filesystem::create_directories(src_path / relPathParentFolder);
		std::filesystem::copy(file, src_path / relPath, std::filesystem::copy_options::overwrite_existing);
	};

	for(const std::filesystem::directory_entry& dir_entry : std::filesystem::recursive_directory_iterator(std::filesystem::current_path())){
		if(pathContainsDirectory(dir_entry.path(), "_cppkg"))
			continue;
		if(dir_entry.is_regular_file() && (dir_entry.path().extension() == ".cpp" || dir_entry.path().extension() == ".c" || dir_entry.path().extension() == ".hpp" || dir_entry.path().extension() == ".h" || dir_entry.path().extension() == ".inc" || dir_entry.path().extension() == ".inl")){
			copyReleventFile(dir_entry.path());
		}
	}

	auto compileCommandsTry = genCompileCommands();
	if(!compileCommandsTry)
		return false;
	std::vector<compileCommand>& compileCommands = *compileCommandsTry;

	std::filesystem::path currentPath = std::filesystem::current_path();
	std::filesystem::current_path(src_path);

	std::mutex compileCommandsRemaining_mut;
	std::atomic<bool> jobFailed = false;
	std::string jobFailedSourceFile;

	std::vector<std::thread> workerThreads;
	for(unsigned int i=0;i<std::thread::hardware_concurrency();i++){
		workerThreads.push_back(std::thread([&](){
			while(true){
				compileCommandsRemaining_mut.lock();
				if(jobFailed || compileCommands.empty()){
					compileCommandsRemaining_mut.unlock();
					return;
				}
				auto cmd = compileCommands.back();
				compileCommands.pop_back();
				compileCommandsRemaining_mut.unlock();
				std::cout<<"Compile $ "<<cmd.fullCommand<<std::endl;
				if(system((cmd.fullCommand + " > " + cmd.sourceFile + ".log 2>&1").c_str()) != 0){
					jobFailed = true;
					jobFailedSourceFile = cmd.sourceFile;
				}
			}
		}));
	}

	for(auto& thread : workerThreads)
		thread.join();

	std::filesystem::current_path(currentPath);

	if(jobFailed){
		std::cout<<"Compilation Failed :("<<std::endl;
		std::cout<<"Error occurred while compiling "<<jobFailedSourceFile<<std::endl;
		auto sourceFileBuildPath = src_path / jobFailedSourceFile;
		std::ifstream logFile(sourceFileBuildPath.string() + ".log");
		if(logFile.is_open())
			std::cout<<"Error log: "<<logFile.rdbuf()<<std::endl;
		else
			std::cout<<"Error: failed to open job build log"<<std::endl;
		return false;
	}

	auto linkCommandTry = genLinkCommand();
	if(!linkCommandTry)
		return false;
	const std::string& linkCommand = *linkCommandTry;
	
	std::cout<<"Link $ "<<linkCommand<<std::endl;
	if(runInSrcPath(linkCommand + " > " + (buildPath/"link.log").string() + " 2>&1") != 0){
		std::cout<<"Linking Failed :("<<std::endl;
		std::ifstream logFile((buildPath/"link.log").string());
		if(logFile.is_open())
			std::cout<<"Error log: "<<logFile.rdbuf()<<std::endl;
		else
			std::cout<<"Error: failed to open job link log"<<std::endl;
		return false;
	}

	if(proj.type == project::LIBRARY){//we should also create a static version.
		auto arCommandTry = genARCommand();
		if(!arCommandTry)
			return false;
		const std::string& arCommand = *arCommandTry;

		std::cout<<"AR $ "<<arCommand<<std::endl;
		if(runInSrcPath(arCommand + " > " + (buildPath/"ar.log").string() + " 2>&1") != 0){
			std::cout<<"Static Lib Creation Failed :("<<std::endl;
			std::ifstream logFile((buildPath/"ar.log").string());
			if(logFile.is_open())
				std::cout<<"Error log: "<<logFile.rdbuf()<<std::endl;
			else
				std::cout<<"Error: failed to open job ar log"<<std::endl;
			return false;
		}
	}

	std::cout<<"Build finished successfully :)"<<std::endl;
	buildInfo lastBuildInfo{proj.os, proj.mode};
	lastBuildInfo.serializeToFile((buildPath / "lastBuildInfo.json").string());

	return true;
}

//we want to generate not the actual commands used on the build/src folder, but that would be used (with the same args, etc...) but on the actual files, so clangd can look for them
bool builder::generateCompileCommandDB(){
	auto src_path = getSrcPath();
	auto compileCommandsTry = genCompileCommands();
	if(!compileCommandsTry)
		return false;
	const std::vector<compileCommand>& compileCommands = *compileCommandsTry;

	nlohmann::json j = nlohmann::json::array();
	for(const auto& cmd : compileCommands){
		nlohmann::json jCommand = {};
		jCommand["directory"] = std::filesystem::current_path().string();
		auto relativeSrcFile = std::filesystem::relative(cmd.sourceFile, src_path);
		std::string relativeCommand = cmd.fullCommand;
		stringReplaceAll(relativeCommand, cmd.sourceFile, relativeSrcFile.string());
		jCommand["command"] = relativeCommand;
		jCommand["file"] = relativeSrcFile.string();
		j.push_back(jCommand);
	}

	jsonSerializable::writeJsonToFile("compile_commands.json", j);
	return true;
}

nlohmann::json builder::buildInfo::serialize() const{
	nlohmann::json j{};
	j["os"] = os.createOsString();
	j["mode"] = (mode == minimalProjectInfo::DEBUG ? "debug" : "release");
	return j;
}

void builder::buildInfo::deserialize(const nlohmann::json& j){
	if(j.contains("os")){
		auto parseTry = osVer::parseOsString(j["os"]);
		if(parseTry)
			os = *parseTry;
	}
	if(j.contains("mode")){
		if(j["mode"] == "debug")
			mode = minimalProjectInfo::DEBUG;
		else if(j["mode"] == "release")
			mode = minimalProjectInfo::RELEASE;
	}
}

