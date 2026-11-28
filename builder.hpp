#pragma once
#include "project.hpp"
#include "depMan.hpp"

class builder{
public:
	minimalProjectInfo& proj;
	depMan& deps;
	builder(depMan& d) : proj(d.proj), deps(d){}
	bool build();
	bool generateCompileCommandDB();

	std::optional<std::string> determineBaseCompilerCMD();
	std::optional<std::string> determineBaseARCMD();

	std::optional<std::string> genCompileFlags();
	std::optional<std::string> genLinkFlags();
	struct compileCommand{
		std::string fullCommand;
		std::string sourceFile;
	};
	std::optional<std::vector<compileCommand>> genCompileCommands();
	std::optional<std::string> genLinkCommand();
	std::optional<std::string> genARCommand();

	const std::vector<std::string>& getAllSourceFiles();

	class buildInfo : public jsonSerializable{
	public:
		buildInfo() = default;
		buildInfo(osVer _os, minimalProjectInfo::build_mode _mode) : os(_os), mode(_mode){}
		osVer os;
		minimalProjectInfo::build_mode mode;
		nlohmann::json serialize() const override;
		void deserialize(const nlohmann::json& j) override;
	};

	std::filesystem::path getSrcPath(bool generateIfMissing = true) const;
	std::filesystem::path getBinPath(bool generateIfMissing = true) const;

private:
	std::optional<std::string> compilerBaseCommand_memo;
	std::optional<std::string> ARBaseCommand_memo;
	std::optional<std::string> compileFlags_memo;
	std::optional<std::string> linkFlags_memo;
	std::optional<std::vector<std::string>> sourceFiles_memo;
	bool isStatic = false;
	static bool checkCommand(const std::string& command);
};

