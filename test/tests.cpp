// SPDX-FileCopyrightText: 2026 PCSX2 Dev Team
// SPDX-License-Identifier: MIT

#include <rashader-lite.h>
#include <cstdio>
#include <cstdlib>
#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

FILE* output;
FILE* errout;

[[noreturn]] void printUsageAndExit(const char* argv0) {
	fprintf(stderr, "Usage: %s [--lenient] shader.slangp\n", argv0);
	exit(EXIT_FAILURE);
}

static bool compileShader(std::vector<uint32_t>* out, const char* glsl, EShLanguage stage, size_t idx, bool lenient) {
	EShMessages messages = static_cast<EShMessages>(EShMsgDefault | EShMsgVulkanRules);
	glslang::TShader shader(stage);
	shader.setStrings(&glsl, 1);
	shader.setEnvTarget(glslang::EshTargetSpv, glslang::EShTargetSpv_1_0);
	if (!shader.parse(GetDefaultResources(), 450, false, messages)) {
		fprintf(errout, "ERROR: GLSL compile failed for %s %zd:\n", stage == EShLangVertex ? "VS" : "FS", idx);
		puts(shader.getInfoLog());
		puts(shader.getInfoDebugLog());
		return false;
	}
	glslang::TProgram program;
	program.addShader(&shader);
	if (!program.link(messages)) {
		fprintf(errout, "ERROR: GLSL link failed for %s %zd\n", stage == EShLangVertex ? "VS" : "FS", idx);
		return false;
	}

	glslang::SpvOptions options;
	options.disableOptimizer = false;
	options.stripDebugInfo = false;
	spv::SpvBuildLogger logger;
	glslang::GlslangToSpv(*program.getIntermediate(stage), *out, &logger, &options);
	std::string spirv_msgs = logger.getAllMessages();
	if (!spirv_msgs.empty())
		fprintf(errout, "WARNING: SPIRV compile had messages: %s\n", spirv_msgs.c_str());
	return true;
}

#ifndef _WIN32
static void mkdir_p(const char* path) {
	std::string dir;
	while (const char* slash = strchr(path, '/')) {
		std::string_view str(path, slash - path);
		dir += str;
		dir.push_back('/');
		if (str != "..")
			mkdir(dir.c_str(), 0755);
		path = slash + 1;
	}
}
#endif

static void open_output(const char* path, bool lenient) {
	if (path) {
		errout = output = fopen(path, "w");
#ifndef _WIN32
		// This makes the testing harness a lot simpler
		if (!output) {
			mkdir_p(path);
			errout = output = fopen(path, "w");
		}
#endif
		if (!output) {
			fprintf(stderr, "Failed to open %s for writing\n", path);
			exit(EXIT_FAILURE);
		}
	} else {
		errout = lenient ? stdout : stderr;
		output = stdout;
	}
}

static const char* get_stage_desc(uint32_t stages) {
	switch (stages) {
		case 1: return "VS";
		case 2: return "FS";
		case 3: return "VS FS";
		default: return "Bad Stage List";
	}
}

static void print_size(rashader::ScaleType type, float scale) {
	if (type == rashader::ScaleType::Absolute)
		fprintf(output, "%g", scale);
	else
		fprintf(output, "%g*%s", scale, to_string(type));
}

static void dump_buffer_binding(const rashader::FilterChain& chain, const rashader::BoundBuffer& buffer, const char* name, bool offsets) {
	if (buffer.contents.empty())
		return;
	fprintf(output, "	%s (%d bytes, %s):\n", name, buffer.size, get_stage_desc(buffer.stages));
	uint32_t max_param = 0;
	uint32_t max_tex = 0;
	uint32_t max_pass = 0;
	for (const rashader::BufferElement& elem : buffer.contents) {
		if (elem.type == rashader::BufferElementType::UserParameter)
			max_param = std::max(max_param, elem.index);
		if (elem.type == rashader::BufferElementType::TextureSize)
			max_tex = std::max(max_tex, elem.index);
		if (elem.type == rashader::BufferElementType::PassOutputSize)
			max_pass = std::max(max_pass, elem.index);
	}
	for (const rashader::BufferElement& elem : buffer.contents) {
		char hist_str[16];
		char offset_str[16];
		if (elem.history) {
			snprintf(hist_str, sizeof(hist_str), " History %d", elem.history);
		} else {
			hist_str[0] = '\0';
		}
		uint32_t size_len = snprintf(nullptr, 0, "%d", buffer.size - 1);
		uint32_t tex_len = snprintf(nullptr, 0, "%d", max_tex);
		uint32_t pass_len = snprintf(nullptr, 0, "%d", max_pass);
		if (offsets)
			snprintf(offset_str, sizeof(offset_str), "%*d: ", size_len, elem.offset);
		else
			offset_str[0] = '\0';
		switch (elem.type) {
			case rashader::BufferElementType::UserParameter:
				fprintf(output, "		%sUser Parameter %s", offset_str, chain.parameters[elem.index].name.c_str());
				if (elem.stages != buffer.stages) {
					fprintf(output, " (%s)\n", elem.stages ? get_stage_desc(elem.stages) : "unused");
				} else {
					fputc('\n', output);
				}
				break;
			case rashader::BufferElementType::TextureSize:
				fprintf(output, "		%sUser Texture %*d (%s) Size\n", offset_str, tex_len, elem.index, chain.textures[elem.index].name.c_str());
				break;
			case rashader::BufferElementType::InputSize:
				fprintf(output, "		%sInput%s Size\n", offset_str, hist_str);
				break;
			case rashader::BufferElementType::PassOutputSize:
				fprintf(output, "		%sPass %*d Output%s Size\n", offset_str, pass_len, elem.index, hist_str);
				break;
			default:
				fprintf(output, "		%s%s\n", offset_str, to_string(elem.type));
				break;
		}
	}
}

int main(int argc, const char* argv[]) {
	const char* ipath = nullptr;
	const char* opath = nullptr;
	bool lenient = false;
	bool dump_shaders = false;
	bool dump_binding_info = false;
	bool dump_execution_plan = false;
	bool print_buffer_offsets = true;
	bool shader_compile_successful = true;
	bool no_compile = false;
	bool spirv_parse_ok = true;
	rashader::SlangParseConfig cfg_slang;
	for (int i = 1; i < argc; i++) {
		if (0 == strcmp(argv[i], "--lenient")) {
			lenient = true;
		} else if (0 == strcmp(argv[i], "--dump-shaders")) {
			dump_shaders = true;
		} else if (0 == strcmp(argv[i], "--dump-bindings")) {
			dump_binding_info = true;
		} else if (0 == strcmp(argv[i], "--dump-execution-plan")) {
			dump_execution_plan = true;
		} else if (0 == strcmp(argv[i], "--no-buffer-offsets")) {
			print_buffer_offsets = false;
		} else if (0 == strcmp(argv[i], "--no-compile")) {
			no_compile = true;
		} else if (0 == strcmp(argv[i], "-o") && i + 1 < argc) {
			opath = argv[++i];
		} else if (ipath) {
			fprintf(stderr, "Multiple input files specified\n");
			printUsageAndExit(argv[0]);
		} else {
			ipath = argv[i];
		}
	}
	if (!ipath) {
		printUsageAndExit(argv[0]);
	}
	open_output(opath, lenient);
	std::vector<rashader::Error> errors;
	std::vector<rashader::SPIRVError> spirv_errors;
	size_t len = strlen(ipath);
	bool is_slangp = ipath[len - 1] == 'p';
	rashader::FilterChain chain = is_slangp ? rashader::parse_slangp(ipath, &errors, cfg_slang) : rashader::parse_slang(ipath, &errors, cfg_slang);
	if (!chain.ok())
		fprintf(errout, "ERROR: Chain not OK\n");

	if (!no_compile) {
		if (!glslang::InitializeProcess()) {
			fprintf(stderr, "Failed to initialize glslang\n");
			return EXIT_FAILURE;
		}
		for (size_t i = 0; i < chain.passes.size(); i++) {
			rashader::Pass& pass = chain.passes[i];
			shader_compile_successful &= compileShader(&pass.vs_spirv, pass.vs_glsl.c_str(), EShLangVertex,   i, lenient);
			shader_compile_successful &= compileShader(&pass.fs_spirv, pass.fs_glsl.c_str(), EShLangFragment, i, lenient);
		}
		glslang::FinalizeProcess();

		spirv_parse_ok = rashader::parse_spirv(chain, &spirv_errors);
	}

	if (!errors.empty()) {
		for (const rashader::Error& error : errors) {
			const char* extra = "";
			const char* extra_join = "";
			if (!error.extra.empty()) {
				extra = error.extra.c_str();
				extra_join = ": ";
			}
			fprintf(errout, "ERROR: %s:%zd: %s%s%s\n", error.file.c_str(), error.line, error.message, extra_join, extra);
		}
	}

	for (size_t i = 0; i < chain.passes.size(); i++) {
		rashader::Pass& pass = chain.passes[i];
		for (rashader::BufferElement& elem : pass.ubo.contents)
			if (elem.type == rashader::BufferElementType::TextureSize && !chain.textures[elem.index].used)
				fprintf(errout, "ERROR: Used size of otherwise unused texture %s\n", chain.textures[elem.index].name.c_str());
		for (rashader::BufferElement& elem : pass.push.contents)
			if (elem.type == rashader::BufferElementType::TextureSize && !chain.textures[elem.index].used)
				fprintf(errout, "ERROR: Used size of otherwise unused texture %s\n", chain.textures[elem.index].name.c_str());
	}

	if (!spirv_errors.empty()) {
		for (const rashader::SPIRVError& error : spirv_errors) {
			const char* target = "";
			const char* target_join = "";
			if (error.target) {
				target = error.target;
				target_join = ": ";
			}
			fprintf(errout, "SPIRV ERROR: %s %d: %s%s%s\n", error.stage ? "FS" : "VS", error.pass, error.message, target_join, target);
		}
	}

	fprintf(output, "%zd passes\n", chain.passes.size());
	for (size_t i = 0; i < chain.passes.size(); i++) {
		rashader::Pass& pass = chain.passes[i];
		fprintf(output, "pass %zd:\n", i);
		if (!pass.name.empty())
			fprintf(output, "	name:    %s\n", pass.name.c_str());
		fprintf(output, "	wrap:    %s\n", to_string(pass.wrap));
		fprintf(output, "	format:  %s\n", to_string(pass.out_format));
		fprintf(output, "	linear:  %s\n", pass.filter_linear ? "true" : "false");
		fprintf(output, "	scale x: %s %g\n", to_string(pass.scale_type_x), pass.scale_x);
		fprintf(output, "	scale y: %s %g\n", to_string(pass.scale_type_y), pass.scale_y);
		if (pass.mipmap_output)
			fprintf(output, "	mipmapped\n");
		if (pass.frame_count_mod)
			fprintf(output, "	frame count mod: %d\n", pass.frame_count_mod);
		if (dump_binding_info) {
			char ubo[16];
			snprintf(ubo, sizeof(ubo), "UBO @ %d", pass.ubo.binding);
			dump_buffer_binding(chain, pass.ubo, ubo, print_buffer_offsets);
			dump_buffer_binding(chain, pass.push, "Push", print_buffer_offsets);
			uint32_t max_binding = 0;
			uint32_t max_tex = 0;
			uint32_t max_pass = 0;
			for (rashader::BoundTexture& tex : pass.bindings) {
				max_binding = std::max(max_binding, tex.binding);
				if (tex.source == rashader::TextureSource::User)
					max_tex = std::max(max_tex, tex.index);
				if (tex.source == rashader::TextureSource::Pass)
					max_pass = std::max(max_pass, tex.index);
			}
			uint32_t binding_len = snprintf(nullptr, 0, "%d", max_binding);
			uint32_t tex_len = snprintf(nullptr, 0, "%d", max_tex);
			uint32_t pass_len = snprintf(nullptr, 0, "%d", max_pass);
			if (!pass.bindings.empty())
				fprintf(output, "	Bound Textures:\n");
			for (rashader::BoundTexture& tex : pass.bindings) {
				char hist_str[16];
				if (tex.history) {
					snprintf(hist_str, sizeof(hist_str), " History %d", tex.history);
				} else {
					hist_str[0] = '\0';
				}
				const char *stages = get_stage_desc(tex.stages);
				switch (tex.source) {
					case rashader::TextureSource::User:
						fprintf(output, "		%s %*d: User Texture %*d (%s)", stages, binding_len, tex.binding, tex_len, tex.index, chain.textures[tex.index].name.c_str());
						break;
					case rashader::TextureSource::Pass:
						fprintf(output, "		%s %*d: Pass %*d Output%s", stages, binding_len, tex.binding, pass_len, tex.index, hist_str);
						break;
					case rashader::TextureSource::Input:
						fprintf(output, "		%s %*d: Input%s", stages, binding_len, tex.binding, hist_str);
						break;
				}
				fprintf(output, " %s %s\n", tex.linear ? "linear" : "nearest", to_string(tex.wrap));
			}
		}
	}

	if (chain.textures.size() == chain.num_explicit_textures)
		fprintf(output, "%zd textures\n", chain.textures.size());
	else if (!chain.num_explicit_textures)
		fprintf(output, "%zd implicit textures\n", chain.textures.size());
	else
		fprintf(output, "%zd textures (%d explicit)\n", chain.textures.size(), chain.num_explicit_textures);
	for (size_t i = 0; i < chain.textures.size(); i++) {
		rashader::Texture& tex = chain.textures[i];
		fprintf(output, "tex %zd%s:\n", i, tex.used ? "" : " (unused)");
		fprintf(output, "	name:   %s\n", tex.name.c_str());
		fprintf(output, "	path:   %s\n", tex.path.c_str());
		fprintf(output, "	linear: %s\n", tex.linear ? "true" : "false");
		fprintf(output, "	mipmap: %s\n", tex.mipmap ? "true" : "false");
		fprintf(output, "	wrap:   %s\n", to_string(tex.wrap));
	}

	if (!chain.num_declared_parameters)
		fprintf(output, "%zd parameters\n", chain.parameters.size());
	else if (chain.parameters.size() == chain.num_declared_parameters)
		fprintf(output, "%zd declared parameters\n", chain.parameters.size());
	else
		fprintf(output, "%zd parameters (%d declared)\n", chain.parameters.size(), chain.num_declared_parameters);
	for (rashader::Parameter& param : chain.parameters) {
		const char *used = param.used ? "" : " (unused)";
		if (param.set) {
			fprintf(output, "param %s [%s] %g %g %g %g = %g%s\n", param.name.c_str(), param.description.c_str(), param.initial, param.minimum, param.maximum, param.step, param.value, used);
		} else {
			fprintf(output, "param %s [%s] %g %g %g %g%s\n", param.name.c_str(), param.description.c_str(), param.initial, param.minimum, param.maximum, param.step, used);
		}
	}
	if (!chain.explicit_parameters.empty()) {
		fprintf(output, "\n%zd explicit parameters:\n", chain.explicit_parameters.size());
		for (uint32_t idx : chain.explicit_parameters)
			fprintf(output, "%s\n", chain.parameters[idx].name.c_str());
	}

	if (dump_execution_plan) {
		rashader::ExecutionPlanner plan(chain);
		fprintf(output, "\nExecution plan:\n");
		fprintf(output, "	%d input history\n", plan.input_history_needed());
		fprintf(output, "	%d shared RTs\n", plan.num_shared_rts());
		fprintf(output, "	%d RTs transitioned after final pass\n", plan.num_final_transition_to_read());
		fprintf(output, "	%zd RTs:\n", plan.num_rts());
		uint32_t rt_len = snprintf(nullptr, 0, "%zd", plan.num_rts() - 1);
		for (size_t i = 0; i < plan.num_rts(); i++) {
			const rashader::ExecutionPlanner::RT& rt = plan.rt(i);
			fprintf(output, "		%*zd: ", rt_len, i);
			if (rt.scale_type_x == rt.scale_type_y && rt.scale_x == rt.scale_y) {
				print_size(rt.scale_type_x, rt.scale_x);
			} else {
				print_size(rt.scale_type_x, rt.scale_x);
				fprintf(output, " x ");
				print_size(rt.scale_type_y, rt.scale_y);
			}
			if (rt.format != rashader::TextureFormat::R8G8B8A8_UNORM)
				fprintf(output, " %s", to_string(rt.format));
			if (rt.mipmapped)
				fprintf(output, " mipmapped");
			if (rt.pass == rashader::ExecutionPlanner::RT::PASS_SHARED)
				fputs(" (shared)\n", output);
			else
				fprintf(output, " for pass %d\n", rt.pass);
		}
		uint32_t pass_len = snprintf(nullptr, 0, "%zd", chain.passes.size() - 1);
		for (size_t i = 0; i < chain.passes.size(); i++) {
			const rashader::ExecutionPlanner::Pass& pass = plan.pass(i);
			bool multiline = pass.num_transition_to_read != 1 || pass.num_transition_to_write != 1;
			fprintf(output, "	Pass %*zd:%s", pass_len, i, multiline ? "\n		" : " ");
			if (pass.num_history_needed) {
				fprintf(output, "RT: %d-%d\n", pass.rt_base, pass.rt_base + pass.num_history_needed);
			} else if (pass.rt_base == UINT32_MAX) {
				fprintf(output, "RT: Output Framebuffer\n");
			} else {
				fprintf(output, "RT: %d\n", pass.rt_base);
			}
			if (pass.num_transition_to_read == 0)
				fprintf(output, "		No read transitions\n");
			else if (pass.num_transition_to_read > 1)
				fprintf(output, "		Read transition pass %zd-%zd\n", i - pass.num_transition_to_read, i - 1);
			if (pass.num_transition_to_write == 0)
				fprintf(output, "		No write transitions\n");
			else if (pass.num_transition_to_write > 1)
				fprintf(output, "		Write transition pass %zd-%zd\n", i, i + pass.num_transition_to_write - 1);
		}
	}

	if (dump_shaders) {
		for (size_t i = 0; i < chain.passes.size(); i++) {
			rashader::Pass& pass = chain.passes[i];
			fprintf(output, "\n==================== Pass %zd VS ====================\n%s\n", i, pass.vs_glsl.c_str());
			fprintf(output, "\n==================== Pass %zd FS ====================\n%s\n", i, pass.fs_glsl.c_str());
		}
	}

	if (opath)
		fclose(output);

	return ((errors.empty() && spirv_errors.empty()) || lenient) && shader_compile_successful && spirv_parse_ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
