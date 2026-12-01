// Copyright (C) 2014 Patryk Nadrowski
// This file is part of the "Irrlicht Engine".
// For conditions of distribution and use, see copyright notice in irrlicht.h

#include "MaterialRenderer.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <new>

#include "EVertexAttributes.h"
#include "IGPUProgrammingServices.h"
#include "IShaderConstantSetCallBack.h"
#include "IVideoDriver.h"
#include "os.h"

#include "Driver.h"

#include "COpenGLCoreTexture.h"
#include "COpenGLCoreCacheHandler.h"

#ifndef GL_PROGRAM_BINARY_LENGTH
#define GL_PROGRAM_BINARY_LENGTH 0x8741
#endif
#ifndef GL_NUM_PROGRAM_BINARY_FORMATS
#define GL_NUM_PROGRAM_BINARY_FORMATS 0x87FE
#endif
#ifndef GL_PROGRAM_BINARY_FORMATS
#define GL_PROGRAM_BINARY_FORMATS 0x87FF
#endif
#ifndef GL_PROGRAM_BINARY_RETRIEVABLE_HINT
#define GL_PROGRAM_BINARY_RETRIEVABLE_HINT 0x8257
#endif

namespace video
{

namespace
{

//! On-disk layout of a cached program binary. The payload is entirely
//! driver-specific; this header only lets us reject truncated or foreign files
//! without trying to interpret the blob.
struct SProgramBinaryHeader
{
	char Magic[4];
	u32 Version;
	u32 Format;
	u32 Size;
};

static_assert(sizeof(SProgramBinaryHeader) == 16,
		"program binary cache header must stay 16 bytes");

constexpr char PROGRAM_BINARY_MAGIC[4] = {'L', 'G', 'P', 'B'};
//! Bump when the cache key inputs or the file layout change.
constexpr u32 PROGRAM_BINARY_CACHE_VERSION = 1;
//! Sanity limit so a corrupt header cannot trigger a huge allocation.
constexpr u32 MAX_PROGRAM_BINARY_SIZE = 16 * 1024 * 1024;

//! Directory configured by the embedding application before device creation.
std::string g_shader_cache_dir;

std::string getGLString(GLenum name)
{
	if (!GL.GetString)
		return {};
	const GLubyte *str = GL.GetString(name);
	return str ? reinterpret_cast<const char *>(str) : std::string();
}

bool parseGLVersion(int &major, int &minor)
{
	const std::string version = getGLString(GL_VERSION);
	if (version.empty())
		return false;
	const char *pos = version.c_str();
	// Desktop: "4.6.0 ...", GLES: "OpenGL ES 3.2 ...".
	const char *es = std::strstr(pos, "OpenGL ES");
	if (es)
		pos = es + std::strlen("OpenGL ES");
	while (*pos && (*pos < '0' || *pos > '9'))
		++pos;
	return std::sscanf(pos, "%d.%d", &major, &minor) == 2;
}

u64 avalanche(u64 h)
{
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdULL;
	h ^= h >> 33;
	h *= 0xc4ceb9fe1a85ec53ULL;
	h ^= h >> 33;
	return h;
}

//! FNV-1a with a final avalanche. Two differently seeded instances are
//! concatenated into a 128-bit key, so a collision would require both hashes
//! to collide at once. This is a strong non-cryptographic hash, not a
//! cryptographic guarantee; the probability is negligible, but a collision
//! would be treated as the same program rather than being detected.
u64 hashBytes(const std::string &data, u64 seed)
{
	u64 h = seed;
	for (unsigned char c : data) {
		h ^= c;
		h *= 0x100000001b3ULL;
	}
	return avalanche(h);
}

std::string hex64(u64 value)
{
	char buf[17];
	std::snprintf(buf, sizeof(buf), "%016llx",
			static_cast<unsigned long long>(value));
	return std::string(buf);
}

} // namespace

void setShaderCacheDir(const char *dir)
{
	g_shader_cache_dir = dir ? dir : "";
	// Normalize away trailing separators; paths are joined with '/'.
	while (!g_shader_cache_dir.empty() &&
			(g_shader_cache_dir.back() == '/' ||
					g_shader_cache_dir.back() == '\\'))
		g_shader_cache_dir.pop_back();
}

COpenGL3MaterialRenderer::COpenGL3MaterialRenderer(COpenGL3DriverBase *driver,
		s32 &outMaterialTypeNr,
		const c8 *vertexShaderProgram,
		const c8 *pixelShaderProgram,
		const c8 *debugName,
		IShaderConstantSetCallBack *callback,
		E_MATERIAL_TYPE baseMaterial,
		s32 userData) :
		Driver(driver),
		CallBack(callback), Alpha(false), Blending(false), Program(0), UserData(userData)
{
	switch (baseMaterial) {
	case EMT_TRANSPARENT_VERTEX_ALPHA:
	case EMT_TRANSPARENT_ALPHA_CHANNEL:
		Alpha = true;
		break;
	case EMT_ONETEXTURE_BLEND:
		Blending = true;
		break;
	default:
		break;
	}

	if (CallBack)
		CallBack->grab();

	init(outMaterialTypeNr, vertexShaderProgram, pixelShaderProgram, debugName);
}

COpenGL3MaterialRenderer::COpenGL3MaterialRenderer(COpenGL3DriverBase *driver,
		IShaderConstantSetCallBack *callback,
		E_MATERIAL_TYPE baseMaterial, s32 userData) :
		Driver(driver),
		CallBack(callback), Alpha(false), Blending(false), Program(0), UserData(userData)
{
	switch (baseMaterial) {
	case EMT_TRANSPARENT_VERTEX_ALPHA:
	case EMT_TRANSPARENT_ALPHA_CHANNEL:
		Alpha = true;
		break;
	case EMT_ONETEXTURE_BLEND:
		Blending = true;
		break;
	default:
		break;
	}

	if (CallBack)
		CallBack->grab();
}

COpenGL3MaterialRenderer::~COpenGL3MaterialRenderer()
{
	if (CallBack)
		CallBack->drop();

	if (Program) {
		GLuint shaders[8];
		GLint count = 0;
		GL.GetAttachedShaders(Program, 8, &count, shaders);

		count = core::min_(count, 8);
		for (GLint i = 0; i < count; ++i)
			GL.DeleteShader(shaders[i]);
		GL.DeleteProgram(Program);
		Program = 0;
	}

	UniformInfo.clear();
	UniformIdCache.clear();
}

GLuint COpenGL3MaterialRenderer::getProgram() const
{
	return Program;
}

void COpenGL3MaterialRenderer::init(s32 &outMaterialTypeNr,
		const c8 *vertexShaderProgram,
		const c8 *pixelShaderProgram,
		const c8 *debugName,
		bool addMaterial)
{
	outMaterialTypeNr = -1;

	Program = GL.CreateProgram();

	// A (re)created program invalidates all previously cached uniform info.
	UniformInfo.clear();
	UniformIdCache.clear();

	if (!Program)
		return;

	// The cache is disabled when no directory was configured. Building the key
	// reads the driver identity strings, so only do it when it can be used.
	const bool cacheable = !g_shader_cache_dir.empty() &&
			isProgramBinarySupported();
	const std::string cache_key = cacheable ?
			makeProgramCacheKey(vertexShaderProgram, pixelShaderProgram) :
			std::string();

	if (cacheable && loadProgramBinary(cache_key)) {
		// A program binary already contains the linked program, including its
		// attribute bindings, so no shader objects need to be compiled here.
		if (setupLinkedProgram()) {
			if (debugName)
				Driver->irrGlObjectLabel(GL_PROGRAM, Program, debugName);

			if (addMaterial)
				outMaterialTypeNr = Driver->addMaterialRenderer(this);
			return;
		}

		// Corrupt or incompatible blob: discard it and compile normally. If
		// that succeeds the fresh binary overwrites the bad cache entry.
		os::Printer::log("Cached GLSL program binary is unusable, recompiling",
				ELL_DEBUG);
		GL.DeleteProgram(Program);
		Program = GL.CreateProgram();
		UniformInfo.clear();
		UniformIdCache.clear();
		if (!Program)
			return;
	}

	if (vertexShaderProgram)
		if (!createShader(GL_VERTEX_SHADER, vertexShaderProgram))
			return;

	if (pixelShaderProgram)
		if (!createShader(GL_FRAGMENT_SHADER, pixelShaderProgram))
			return;

	for (u32 i = 0; i < EVA_COUNT; ++i)
		GL.BindAttribLocation(Program, i, sBuiltInVertexAttributeNames[i]);

	if (!linkProgram(cacheable))
		return;

	if (cacheable)
		saveProgramBinary(cache_key);

	if (debugName)
		Driver->irrGlObjectLabel(GL_PROGRAM, Program, debugName);

	if (addMaterial)
		outMaterialTypeNr = Driver->addMaterialRenderer(this);
}

bool COpenGL3MaterialRenderer::OnRender(IMaterialRendererServices *service, E_VERTEX_TYPE vtxtype)
{
	if (CallBack && Program)
		CallBack->OnSetConstants(this, UserData);

	return true;
}

void COpenGL3MaterialRenderer::OnSetMaterial(const video::SMaterial &material,
		const video::SMaterial &lastMaterial,
		bool resetAllRenderstates,
		video::IMaterialRendererServices *services)
{
	COpenGL3CacheHandler *cacheHandler = Driver->getCacheHandler();

	cacheHandler->setProgram(Program);

	Driver->setBasicRenderStates(material, lastMaterial, resetAllRenderstates);

	if (Alpha) {
		cacheHandler->setBlend(true);
		cacheHandler->setBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	} else if (Blending) {
		E_BLEND_FACTOR srcRGBFact, dstRGBFact, srcAlphaFact, dstAlphaFact;
		E_MODULATE_FUNC modulate;
		u32 alphaSource;
		unpack_textureBlendFuncSeparate(srcRGBFact, dstRGBFact, srcAlphaFact, dstAlphaFact, modulate, alphaSource, material.MaterialTypeParam);

		cacheHandler->setBlendFuncSeparate(Driver->getGLBlend(srcRGBFact), Driver->getGLBlend(dstRGBFact),
				Driver->getGLBlend(srcAlphaFact), Driver->getGLBlend(dstAlphaFact));

		cacheHandler->setBlend(true);
	}

	if (CallBack)
		CallBack->OnSetMaterial(material);
}

void COpenGL3MaterialRenderer::OnUnsetMaterial()
{
}

bool COpenGL3MaterialRenderer::isTransparent() const
{
	return (Alpha || Blending);
}

s32 COpenGL3MaterialRenderer::getRenderCapability() const
{
	return 0;
}

bool COpenGL3MaterialRenderer::createShader(GLenum shaderType, const char *shader)
{
	if (Program) {
		GLuint shaderHandle = GL.CreateShader(shaderType);
		GL.ShaderSource(shaderHandle, 1, &shader, NULL);
		GL.CompileShader(shaderHandle);

		GLint status = 0;

		GL.GetShaderiv(shaderHandle, GL_COMPILE_STATUS, &status);

		if (status != GL_TRUE) {
			os::Printer::log("GLSL shader failed to compile", ELL_ERROR);

			GLint maxLength = 0;
			GLint length;

			GL.GetShaderiv(shaderHandle, GL_INFO_LOG_LENGTH,
					&maxLength);

			if (maxLength) {
				GLchar *infoLog = new GLchar[maxLength];
				GL.GetShaderInfoLog(shaderHandle, maxLength, &length, infoLog);
				os::Printer::log(reinterpret_cast<const c8 *>(infoLog), ELL_ERROR);
				delete[] infoLog;
			}

			return false;
		}

		GL.AttachShader(Program, shaderHandle);
	}

	return true;
}

bool COpenGL3MaterialRenderer::linkProgram(bool cacheable)
{
	if (Program) {
		// UniformInfo and the name cache are rebuilt from the linked program.
		UniformInfo.clear();
		UniformIdCache.clear();

		// Ask the driver to keep the binary retrievable. This hint is only
		// valid before linking and only needed when the disk cache is in use.
		if (cacheable)
			GL.ProgramParameteri(Program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT,
					GL_TRUE);

		GL.LinkProgram(Program);

		GLint status = 0;

		GL.GetProgramiv(Program, GL_LINK_STATUS, &status);

		if (!status) {
			os::Printer::log("GLSL shader program failed to link", ELL_ERROR);

			GLint maxLength = 0;
			GLsizei length;

			GL.GetProgramiv(Program, GL_INFO_LOG_LENGTH, &maxLength);

			if (maxLength) {
				GLchar *infoLog = new GLchar[maxLength];
				GL.GetProgramInfoLog(Program, maxLength, &length, infoLog);
				os::Printer::log(reinterpret_cast<const c8 *>(infoLog), ELL_ERROR);
				delete[] infoLog;
			}

			return false;
		}

		return setupLinkedProgram();
	}

	return true;
}

bool COpenGL3MaterialRenderer::setupLinkedProgram()
{
	if (!Program)
		return false;

	UniformInfo.clear();
	UniformIdCache.clear();

	// This binding is program state, but not every driver preserves it when a
	// program is recreated from a binary, so apply it for both paths.
	GLuint blockIndex = GL.GetUniformBlockIndex(Program, "JointMatrices");
	if (GL_INVALID_INDEX != blockIndex) {
		GL.UniformBlockBinding(Program, blockIndex, 0);
		Skinning = true;
	}

	GLint num = 0;

	GL.GetProgramiv(Program, GL_ACTIVE_UNIFORMS, &num);

	if (num == 0)
		return true;

	GLint maxlen = 0;

	GL.GetProgramiv(Program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxlen);

	if (maxlen == 0) {
		os::Printer::log("GLSL: failed to retrieve uniform information", ELL_ERROR);
		return false;
	}

	// seems that some implementations use an extra null terminator.
	++maxlen;
	std::vector<c8> buf(maxlen);

	UniformInfo.reserve(num);

	for (GLint i = 0; i < num; ++i) {
		SUniformInfo ui;
		memset(buf.data(), 0, buf.size());

		GLint size;
		GL.GetActiveUniform(Program, i, maxlen, 0, &size, &ui.type, reinterpret_cast<GLchar *>(buf.data()));

		// array support, workaround for some bugged drivers.
		for (s32 i = 0; i < maxlen; ++i) {
			if (buf[i] == '[' || buf[i] == '\0')
				break;

			ui.name += buf[i];
		}

		ui.location = GL.GetUniformLocation(Program, buf.data());

		UniformInfo.push_back(std::move(ui));
	}

	return true;
}

bool COpenGL3MaterialRenderer::isProgramBinarySupported() const
{
	// All three entry points are required; the loader leaves them null when the
	// platform does not provide them.
	if (!GL.GetProgramBinary || !GL.ProgramBinary || !GL.ProgramParameteri)
		return false;

	int major = 0, minor = 0;
	if (!parseGLVersion(major, minor))
		return false;

	if (Driver->getDriverType() == EDT_OGLES2) {
		// Core in GLES 3.0. GLES 2.0 would need the OES variant of all three
		// entry points, which the loader does not provide, so keep it off.
		return major >= 3;
	}

	// Core in desktop GL 4.1, extension on earlier 3.x contexts. The engine
	// only creates 3.2+ compatibility contexts, so this is sufficient.
	return major > 4 || (major == 4 && minor >= 1) ||
			Driver->queryExtension("GL_ARB_get_program_binary");
}

std::string COpenGL3MaterialRenderer::makeProgramCacheKey(
		const c8 *vertexShaderProgram, const c8 *pixelShaderProgram) const
{
	// A program binary is only valid for the exact driver and shader source
	// that produced it. Mix all of that into the key, with explicit separators
	// so that different source/identity combinations cannot alias by simple
	// concatenation. Bump PROGRAM_BINARY_CACHE_VERSION when this changes.
	std::string material;
	material.reserve(1024);

	material += "luanti-gl-program-cache-v";
	material += std::to_string(PROGRAM_BINARY_CACHE_VERSION);
	material += '\0';

	// GL identity strings: vendor, renderer and version (plus GLSL version).
	material += getGLString(GL_VENDOR);
	material += '\0';
	material += Driver->getVendorInfo().c_str();
	material += '\0';
	material += getGLString(GL_RENDERER);
	material += '\0';
	material += getGLString(GL_VERSION);
	material += '\0';
	material += getGLString(GL_SHADING_LANGUAGE_VERSION);
	material += '\0';

	// Driver type distinguishes GL3 from GLES2 even if the strings match.
	material += std::to_string(static_cast<int>(Driver->getDriverType()));
	material += '\0';

	// Attribute bindings are part of the linked program. Including the binding
	// count makes a future change to EVertexAttributes invalidate old binaries.
	material += std::to_string(static_cast<int>(EVA_COUNT));
	material += '\0';

	// The final shader text (Luanti injects its own defines/headers before
	// handing it to Irrlicht, so this covers those changes too).
	material += vertexShaderProgram ? vertexShaderProgram : "";
	material += '\0';
	material += pixelShaderProgram ? pixelShaderProgram : "";

	return hex64(hashBytes(material, 0xcbf29ce484222325ULL)) +
			hex64(hashBytes(material, 0x9e3779b97f4a7c15ULL));
}

bool COpenGL3MaterialRenderer::loadProgramBinary(const std::string &cacheKey)
{
	if (g_shader_cache_dir.empty() || cacheKey.empty())
		return false;

	const std::string path = g_shader_cache_dir + "/" + cacheKey + ".bin";

	std::ifstream file(path, std::ios::binary | std::ios::ate);
	if (!file)
		return false;

	const std::streamoff fileSize = file.tellg();
	if (fileSize < static_cast<std::streamoff>(sizeof(SProgramBinaryHeader)) ||
			fileSize > static_cast<std::streamoff>(sizeof(SProgramBinaryHeader) +
					MAX_PROGRAM_BINARY_SIZE))
		return false;

	file.seekg(0, std::ios::beg);
	SProgramBinaryHeader header;
	file.read(reinterpret_cast<char *>(&header), sizeof(header));
	if (!file)
		return false;

	if (memcmp(header.Magic, PROGRAM_BINARY_MAGIC, sizeof(header.Magic)) != 0 ||
			header.Version != PROGRAM_BINARY_CACHE_VERSION ||
			header.Size == 0 ||
			header.Size != static_cast<u32>(fileSize -
					static_cast<std::streamoff>(sizeof(header))) ||
			header.Size > MAX_PROGRAM_BINARY_SIZE)
		return false;

	// Only hand the driver a format it advertised; otherwise glProgramBinary
	// would reject it (and possibly raise a GL error we would have to drain).
	GLint formatCount = 0;
	GL.GetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formatCount);
	if (formatCount <= 0)
		return false;

	std::vector<GLint> formats(formatCount);
	GL.GetIntegerv(GL_PROGRAM_BINARY_FORMATS, formats.data());

	bool formatSupported = false;
	for (GLint format : formats) {
		if (static_cast<GLenum>(format) == header.Format) {
			formatSupported = true;
			break;
		}
	}
	if (!formatSupported)
		return false;

	std::vector<char> blob;
	try {
		blob.resize(header.Size);
	} catch (const std::bad_alloc &) {
		return false;
	}

	file.read(blob.data(), static_cast<std::streamsize>(blob.size()));
	if (!file)
		return false;

	GL.ProgramBinary(Program, header.Format, blob.data(),
			static_cast<GLsizei>(blob.size()));

	GLint status = 0;
	GL.GetProgramiv(Program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE) {
		os::Printer::log("Cached GLSL program binary was rejected by the driver",
				ELL_DEBUG);
		return false;
	}

	return true;
}

void COpenGL3MaterialRenderer::saveProgramBinary(const std::string &cacheKey)
{
	if (g_shader_cache_dir.empty() || cacheKey.empty() || !Program)
		return;

	GLint length = 0;
	GL.GetProgramiv(Program, GL_PROGRAM_BINARY_LENGTH, &length);
	if (length <= 0 || static_cast<u32>(length) > MAX_PROGRAM_BINARY_SIZE)
		return;

	GLint formatCount = 0;
	GL.GetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formatCount);
	if (formatCount <= 0)
		return;

	std::vector<char> blob;
	try {
		blob.resize(length);
	} catch (const std::bad_alloc &) {
		return;
	}

	GLsizei written = 0;
	GLenum format = 0;
	GL.GetProgramBinary(Program, length, &written, &format, blob.data());
	if (written <= 0 || format == 0)
		return;

	blob.resize(written);

	SProgramBinaryHeader header;
	memcpy(header.Magic, PROGRAM_BINARY_MAGIC, sizeof(header.Magic));
	header.Version = PROGRAM_BINARY_CACHE_VERSION;
	header.Format = format;
	header.Size = static_cast<u32>(blob.size());

	const std::string path = g_shader_cache_dir + "/" + cacheKey + ".bin";
	const std::string tmpPath = path + ".tmp";

	{
		std::ofstream file(tmpPath, std::ios::binary | std::ios::trunc);
		if (!file)
			return;

		file.write(reinterpret_cast<const char *>(&header), sizeof(header));
		file.write(blob.data(), static_cast<std::streamsize>(blob.size()));
		file.flush();

		if (!file) {
			file.close();
			std::remove(tmpPath.c_str());
			return;
		}
	}

	// Replace the final file only after the complete blob was written. On
	// Windows rename() does not replace an existing file, hence the retry.
	if (std::rename(tmpPath.c_str(), path.c_str()) != 0) {
		std::remove(path.c_str());
		if (std::rename(tmpPath.c_str(), path.c_str()) != 0) {
			std::remove(tmpPath.c_str());
			return;
		}
	}
}

void COpenGL3MaterialRenderer::setBasicRenderStates(const SMaterial &material,
		const SMaterial &lastMaterial,
		bool resetAllRenderstates)
{
	Driver->setBasicRenderStates(material, lastMaterial, resetAllRenderstates);
}

s32 COpenGL3MaterialRenderer::getVertexShaderConstantID(const c8 *name)
{
	return getPixelShaderConstantID(name);
}

s32 COpenGL3MaterialRenderer::getPixelShaderConstantID(const c8 *name)
{
	if (!name)
		return -1;

	auto it = UniformIdCache.find(name);
	if (it != UniformIdCache.end())
		return it->second;

	s32 id = -1;
	for (u32 i = 0; i < UniformInfo.size(); ++i) {
		if (UniformInfo[i].name == name) {
			id = static_cast<s32>(i);
			break;
		}
	}

	// Also cache misses, they are queried repeatedly for optional uniforms.
	UniformIdCache.emplace(name, id);
	return id;
}

bool COpenGL3MaterialRenderer::setVertexShaderConstant(s32 index, const f32 *floats, int count)
{
	return setPixelShaderConstant(index, floats, count);
}

bool COpenGL3MaterialRenderer::setVertexShaderConstant(s32 index, const s32 *ints, int count)
{
	return setPixelShaderConstant(index, ints, count);
}

bool COpenGL3MaterialRenderer::setVertexShaderConstant(s32 index, const u32 *ints, int count)
{
	return setPixelShaderConstant(index, ints, count);
}

bool COpenGL3MaterialRenderer::setPixelShaderConstant(s32 index, const f32 *floats, int count)
{
	if (index < 0 || UniformInfo[index].location < 0)
		return false;

	bool status = true;

	switch (UniformInfo[index].type) {
	case GL_FLOAT:
		GL.Uniform1fv(UniformInfo[index].location, count, floats);
		break;
	case GL_FLOAT_VEC2:
		GL.Uniform2fv(UniformInfo[index].location, count / 2, floats);
		break;
	case GL_FLOAT_VEC3:
		GL.Uniform3fv(UniformInfo[index].location, count / 3, floats);
		break;
	case GL_FLOAT_VEC4:
		GL.Uniform4fv(UniformInfo[index].location, count / 4, floats);
		break;
	case GL_FLOAT_MAT2:
		GL.UniformMatrix2fv(UniformInfo[index].location, count / 4, false, floats);
		break;
	case GL_FLOAT_MAT3:
		GL.UniformMatrix3fv(UniformInfo[index].location, count / 9, false, floats);
		break;
	case GL_FLOAT_MAT4:
		GL.UniformMatrix4fv(UniformInfo[index].location, count / 16, false, floats);
		break;
	case GL_SAMPLER_2D:
	case GL_SAMPLER_CUBE: {
		if (floats) {
			const GLint id = (GLint)(*floats);
			GL.Uniform1iv(UniformInfo[index].location, 1, &id);
		} else
			status = false;
	} break;
	default:
		status = false;
		break;
	}

	return status;
}

bool COpenGL3MaterialRenderer::setPixelShaderConstant(s32 index, const s32 *ints, int count)
{
	if (index < 0 || UniformInfo[index].location < 0)
		return false;

	bool status = true;

	switch (UniformInfo[index].type) {
	case GL_INT:
	case GL_BOOL:
		GL.Uniform1iv(UniformInfo[index].location, count, ints);
		break;
	case GL_INT_VEC2:
	case GL_BOOL_VEC2:
		GL.Uniform2iv(UniformInfo[index].location, count / 2, ints);
		break;
	case GL_INT_VEC3:
	case GL_BOOL_VEC3:
		GL.Uniform3iv(UniformInfo[index].location, count / 3, ints);
		break;
	case GL_INT_VEC4:
	case GL_BOOL_VEC4:
		GL.Uniform4iv(UniformInfo[index].location, count / 4, ints);
		break;
	case GL_SAMPLER_2D:
	case GL_SAMPLER_CUBE:
		GL.Uniform1iv(UniformInfo[index].location, 1, ints);
		break;
	default:
		status = false;
		break;
	}

	return status;
}

bool COpenGL3MaterialRenderer::setPixelShaderConstant(s32 index, const u32 *ints, int count)
{
	os::Printer::log("Unsigned int support is unimplemented", ELL_WARNING);
	return false;
}

IVideoDriver *COpenGL3MaterialRenderer::getVideoDriver()
{
	return Driver;
}

}
