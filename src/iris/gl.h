// The OpenGL side of the shader-pack backend: a context of its own (a hidden window, the
// compatibility profile, so that a pack written against the old built-ins — gl_Vertex,
// gl_ModelViewMatrix, ftransform, gl_FragData — compiles as it is), the functions past
// OpenGL 1.1 looked up at run time, and what the driver says it can do.
//
// Independently written for NIMBY 3D; nothing here is taken from another shader loader.
#pragma once
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

// OpenGL 1.1 and WGL, from the system's opengl32.dll: looked up when the first context is opened
// instead of imported, so that nothing of OpenGL is loaded into the game unless a shader pack is
// used (the add-on is a Direct3D 11 renderer otherwise).
#define N3D_IRIS_GL11_FUNCS(X) X(glAlphaFunc) X(glBindTexture) X(glColorPointer) X(glDeleteTextures) X(glDepthFunc) X(glDepthMask) X(glDisable) X(glDrawArrays) X(glDrawElements) X(glEnable) X(glEnableClientState) X(glFinish) X(glFlush) X(glGenTextures) X(glGetError) X(glGetIntegerv) X(glGetString) X(glLoadIdentity) X(glLoadMatrixf) X(glMatrixMode) X(glNormalPointer) X(glPixelStorei) X(glReadBuffer) X(glReadPixels) X(glTexCoordPointer) X(glTexImage1D) X(glTexImage2D) X(glTexSubImage2D) X(glTexParameterfv) X(glTexParameteri) X(glVertexPointer) X(glViewport) X(wglCreateContext) X(wglDeleteContext) X(wglGetProcAddress) X(wglMakeCurrent) X(wglGetCurrentContext) X(wglGetCurrentDC)
#define N3D_IRIS_GL11_DECLARE(name) inline decltype(&::name) n3d_##name = nullptr;
N3D_IRIS_GL11_FUNCS(N3D_IRIS_GL11_DECLARE)
#undef N3D_IRIS_GL11_DECLARE
#define glAlphaFunc n3d_glAlphaFunc
#define glBindTexture n3d_glBindTexture
#define glColorPointer n3d_glColorPointer
#define glDeleteTextures n3d_glDeleteTextures
#define glDepthFunc n3d_glDepthFunc
#define glDepthMask n3d_glDepthMask
#define glDisable n3d_glDisable
#define glDrawArrays n3d_glDrawArrays
#define glDrawElements n3d_glDrawElements
#define glEnable n3d_glEnable
#define glEnableClientState n3d_glEnableClientState
#define glFinish n3d_glFinish
#define glFlush n3d_glFlush
#define glGenTextures n3d_glGenTextures
#define glGetError n3d_glGetError
#define glGetIntegerv n3d_glGetIntegerv
#define glGetString n3d_glGetString
#define glLoadIdentity n3d_glLoadIdentity
#define glLoadMatrixf n3d_glLoadMatrixf
#define glMatrixMode n3d_glMatrixMode
#define glNormalPointer n3d_glNormalPointer
#define glPixelStorei n3d_glPixelStorei
#define glReadBuffer n3d_glReadBuffer
#define glReadPixels n3d_glReadPixels
#define glTexCoordPointer n3d_glTexCoordPointer
#define glTexImage1D n3d_glTexImage1D
#define glTexImage2D n3d_glTexImage2D
#define glTexSubImage2D n3d_glTexSubImage2D
#define glTexParameterfv n3d_glTexParameterfv
#define glTexParameteri n3d_glTexParameteri
#define glVertexPointer n3d_glVertexPointer
#define glViewport n3d_glViewport
#define wglCreateContext n3d_wglCreateContext
#define wglDeleteContext n3d_wglDeleteContext
#define wglGetProcAddress n3d_wglGetProcAddress
#define wglMakeCurrent n3d_wglMakeCurrent
#define wglGetCurrentContext n3d_wglGetCurrentContext
#define wglGetCurrentDC n3d_wglGetCurrentDC

// opengl32.dll from the system folder (never one beside the game) and the functions above from it
inline HMODULE &opengl32_module()
{
	static HMODULE m = nullptr;
	return m;
}
inline bool load_opengl32(std::string &err)
{
	HMODULE &m = opengl32_module();
	if (m != nullptr)
		return true;
	HMODULE lib = LoadLibraryExW(L"opengl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (lib == nullptr)
	{
		err = "the system's opengl32.dll could not be loaded";
		return false;
	}
	std::string missing;
#define N3D_IRIS_GL11_LOAD(name)                                                      \
	n3d_##name = reinterpret_cast<decltype(n3d_##name)>(reinterpret_cast<void *>(GetProcAddress(lib, #name))); \
	if (n3d_##name == nullptr)                                                          \
		missing += std::string(missing.empty() ? "" : ", ") + #name;
	N3D_IRIS_GL11_FUNCS(N3D_IRIS_GL11_LOAD)
#undef N3D_IRIS_GL11_LOAD
	if (!missing.empty())
	{
		err = "opengl32.dll lacks " + missing;
		FreeLibrary(lib);
		return false;
	}
	m = lib;
	return true;
}

namespace n3d::iris
{
// every function past OpenGL 1.1 the backend calls
#define N3D_IRIS_GL_FUNCS(X)                                                          \
	X(PFNGLGENBUFFERSPROC, glGenBuffers)                                              \
	X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers)                                        \
	X(PFNGLBINDBUFFERPROC, glBindBuffer)                                              \
	X(PFNGLBUFFERDATAPROC, glBufferData)                                              \
	X(PFNGLBUFFERSUBDATAPROC, glBufferSubData)                                        \
	X(PFNGLGETBUFFERSUBDATAPROC, glGetBufferSubData)                                  \
	X(PFNGLCOPYBUFFERSUBDATAPROC, glCopyBufferSubData)                                \
	X(PFNGLFENCESYNCPROC, glFenceSync)                                                \
	X(PFNGLCLIENTWAITSYNCPROC, glClientWaitSync)                                      \
	X(PFNGLDELETESYNCPROC, glDeleteSync)                                              \
	X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase)                                      \
	X(PFNGLCLEARBUFFERDATAPROC, glClearBufferData)                                    \
	X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays)                                    \
	X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays)                              \
	X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)                                    \
	X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray)                    \
	X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray)                  \
	X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer)                            \
	X(PFNGLVERTEXATTRIBIPOINTERPROC, glVertexAttribIPointer)                          \
	X(PFNGLVERTEXATTRIB4FPROC, glVertexAttrib4f)                                      \
	X(PFNGLVERTEXATTRIBI4IPROC, glVertexAttribI4i)                                    \
	X(PFNGLCLIENTACTIVETEXTUREPROC, glClientActiveTexture)                            \
	X(PFNGLMULTITEXCOORD4FPROC, glMultiTexCoord4f)                                    \
	X(PFNGLCREATESHADERPROC, glCreateShader)                                          \
	X(PFNGLSHADERSOURCEPROC, glShaderSource)                                          \
	X(PFNGLCOMPILESHADERPROC, glCompileShader)                                        \
	X(PFNGLGETSHADERIVPROC, glGetShaderiv)                                            \
	X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog)                                  \
	X(PFNGLDELETESHADERPROC, glDeleteShader)                                          \
	X(PFNGLCREATEPROGRAMPROC, glCreateProgram)                                        \
	X(PFNGLATTACHSHADERPROC, glAttachShader)                                          \
	X(PFNGLLINKPROGRAMPROC, glLinkProgram)                                            \
	X(PFNGLGETPROGRAMIVPROC, glGetProgramiv)                                          \
	X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog)                                \
	X(PFNGLUSEPROGRAMPROC, glUseProgram)                                              \
	X(PFNGLDELETEPROGRAMPROC, glDeleteProgram)                                        \
	X(PFNGLBINDATTRIBLOCATIONPROC, glBindAttribLocation)                              \
	X(PFNGLGETATTRIBLOCATIONPROC, glGetAttribLocation)                                \
	X(PFNGLGETACTIVEATTRIBPROC, glGetActiveAttrib)                                    \
	X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                              \
	X(PFNGLGETACTIVEUNIFORMPROC, glGetActiveUniform)                                  \
	X(PFNGLUNIFORM1IPROC, glUniform1i)                                                \
	X(PFNGLUNIFORM2IPROC, glUniform2i)                                                \
	X(PFNGLUNIFORM3IPROC, glUniform3i)                                                \
	X(PFNGLUNIFORM4IPROC, glUniform4i)                                                \
	X(PFNGLUNIFORM1UIPROC, glUniform1ui)                                              \
	X(PFNGLUNIFORM1FPROC, glUniform1f)                                                \
	X(PFNGLUNIFORM2FPROC, glUniform2f)                                                \
	X(PFNGLUNIFORM3FPROC, glUniform3f)                                                \
	X(PFNGLUNIFORM4FPROC, glUniform4f)                                                \
	X(PFNGLUNIFORMMATRIX3FVPROC, glUniformMatrix3fv)                                  \
	X(PFNGLUNIFORMMATRIX4FVPROC, glUniformMatrix4fv)                                  \
	X(PFNGLGETPROGRAMINTERFACEIVPROC, glGetProgramInterfaceiv)                        \
	X(PFNGLGETPROGRAMRESOURCENAMEPROC, glGetProgramResourceName)                      \
	X(PFNGLGETPROGRAMRESOURCEIVPROC, glGetProgramResourceiv)                          \
	X(PFNGLSHADERSTORAGEBLOCKBINDINGPROC, glShaderStorageBlockBinding)                \
	X(PFNGLACTIVETEXTUREPROC, glActiveTexture)                                        \
	X(PFNGLTEXIMAGE3DPROC, glTexImage3D)                                              \
	X(PFNGLTEXSUBIMAGE3DPROC, glTexSubImage3D)                                        \
	X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap)                                      \
	X(PFNGLBINDIMAGETEXTUREPROC, glBindImageTexture)                                  \
	X(PFNGLCLEARTEXIMAGEPROC, glClearTexImage)                                        \
	X(PFNGLCOPYIMAGESUBDATAPROC, glCopyImageSubData)                                  \
	X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers)                                    \
	X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers)                              \
	X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer)                                    \
	X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D)                          \
	X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus)                      \
	X(PFNGLDRAWBUFFERSPROC, glDrawBuffers)                                            \
	X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer)                                    \
	X(PFNGLCLEARBUFFERFVPROC, glClearBufferfv)                                        \
	X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate)                                \
	X(PFNGLBLENDFUNCSEPARATEIPROC, glBlendFuncSeparatei)                              \
	X(PFNGLENABLEIPROC, glEnablei)                                                    \
	X(PFNGLDISABLEIPROC, glDisablei)                                                  \
	X(PFNGLDISPATCHCOMPUTEPROC, glDispatchCompute)                                    \
	X(PFNGLMEMORYBARRIERPROC, glMemoryBarrier)                                        \
	X(PFNGLGENQUERIESPROC, glGenQueries)                                              \
	X(PFNGLDELETEQUERIESPROC, glDeleteQueries)                                        \
	X(PFNGLQUERYCOUNTERPROC, glQueryCounter)                                          \
	X(PFNGLGETQUERYOBJECTUI64VPROC, glGetQueryObjectui64v)                            \
	X(PFNGLDEBUGMESSAGECALLBACKPROC, glDebugMessageCallback)                          \
	X(PFNGLGETSTRINGIPROC, glGetStringi)                                              \
	X(PFNGLGENSAMPLERSPROC, glGenSamplers)                                            \
	X(PFNGLDELETESAMPLERSPROC, glDeleteSamplers)                                      \
	X(PFNGLBINDSAMPLERPROC, glBindSampler)                                            \
	X(PFNGLSAMPLERPARAMETERIPROC, glSamplerParameteri)                                \
	X(PFNGLPATCHPARAMETERIPROC, glPatchParameteri)                                    \
	X(PFNGLBLENDEQUATIONSEPARATEPROC, glBlendEquationSeparate)                        \
	X(PFNGLGETTEXTURESUBIMAGEPROC, glGetTextureSubImage)                              \
	X(PFNGLGETTEXTURELEVELPARAMETERIVPROC, glGetTextureLevelParameteriv)              \
	X(PFNGLMAPBUFFERRANGEPROC, glMapBufferRange)                                      \
	X(PFNGLUNMAPBUFFERPROC, glUnmapBuffer)

#define N3D_IRIS_DECLARE(type, name) inline type name = nullptr;
N3D_IRIS_GL_FUNCS(N3D_IRIS_DECLARE)
#undef N3D_IRIS_DECLARE

// sharing a D3D11 texture with the context (WGL_NV_DX_interop2), when the driver has it
inline PFNWGLDXOPENDEVICENVPROC wglDXOpenDeviceNV_ = nullptr;
inline PFNWGLDXCLOSEDEVICENVPROC wglDXCloseDeviceNV_ = nullptr;
inline PFNWGLDXREGISTEROBJECTNVPROC wglDXRegisterObjectNV_ = nullptr;
inline PFNWGLDXUNREGISTEROBJECTNVPROC wglDXUnregisterObjectNV_ = nullptr;
inline PFNWGLDXLOCKOBJECTSNVPROC wglDXLockObjectsNV_ = nullptr;
inline PFNWGLDXUNLOCKOBJECTSNVPROC wglDXUnlockObjectsNV_ = nullptr;

// what the backend is doing, for the driver's messages to say where they came from (kept only
// while someone listens: a debug context, or a test that says what crashed; otherwise building the
// words cost every pass of every frame)
inline std::string gl_step;
inline bool gl_step_on = true;

// What the context can do, as the backend negotiates a pack's features against it.
struct GlCaps
{
	int major = 0, minor = 0;
	bool compatibility = false; // the old built-ins are there
	bool compute = false;       // 4.3: compute shaders, storage buffers, image load/store
	bool ssbo = false;
	bool images = false;
	bool geometry = false;      // 3.2
	bool tessellation = false;  // 4.0
	bool dx_interop = false;    // WGL_NV_DX_interop2
	int max_draw_buffers = 0, max_color_attachments = 0, max_texture_size = 0, max_image_units = 0, max_ssbo_bindings = 0;
	std::string vendor, renderer, version, glsl;
	std::set<std::string> extensions; // the driver's (a shader's #ifdef GL_ARB_... sees these)
};

// A context that is not on any screen: it renders into its own framebuffers only.
class GlContext
{
public:
	~GlContext() { close(); }
	// `message_only`: the window is one that only takes messages (HWND_MESSAGE): never on the screen,
	// and no broadcast reaches it, so a thread that does not pump messages (a game's render thread)
	// keeps no other program waiting
	bool open(std::string &err, bool debug = true, bool message_only = false)
	{
		close();
		if (!load_opengl32(err))
			return false;
		gl_step_on = debug;
		WNDCLASSW wc = {};
		wc.lpfnWndProc = DefWindowProcW;
		wc.hInstance = GetModuleHandleW(nullptr);
		wc.lpszClassName = L"n3d_iris_gl";
		RegisterClassW(&wc); // (already registered: fine)
		wnd_ = CreateWindowExW(0, wc.lpszClassName, L"n3d iris", WS_POPUP, 0, 0, 16, 16, message_only ? HWND_MESSAGE : nullptr, nullptr, wc.hInstance, nullptr);
		if (wnd_ == nullptr)
			return fail(err, "could not create the hidden window");
		dc_ = GetDC(wnd_);
		PIXELFORMATDESCRIPTOR pfd = {};
		pfd.nSize = sizeof pfd;
		pfd.nVersion = 1;
		pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
		pfd.iPixelType = PFD_TYPE_RGBA;
		pfd.cColorBits = 32;
		pfd.cDepthBits = 24;
		const int pf = ChoosePixelFormat(dc_, &pfd);
		if (pf == 0 || !SetPixelFormat(dc_, pf, &pfd))
			return fail(err, "no pixel format for OpenGL");
		HGLRC boot = wglCreateContext(dc_);
		if (boot == nullptr || !wglMakeCurrent(dc_, boot))
		{
			if (boot != nullptr)
				wglDeleteContext(boot);
			return fail(err, "the driver gave no OpenGL context");
		}
		const auto create = reinterpret_cast<PFNWGLCREATECONTEXTATTRIBSARBPROC>(wglGetProcAddress("wglCreateContextAttribsARB"));
		if (create != nullptr)
		{
			// the newest compatibility profile the driver gives
			static const int versions[][2] = { { 4, 6 }, { 4, 5 }, { 4, 3 }, { 4, 0 }, { 3, 3 } };
			for (const auto &v : versions)
			{
				const int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB, v[0], WGL_CONTEXT_MINOR_VERSION_ARB, v[1], WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB,
					WGL_CONTEXT_FLAGS_ARB, debug ? WGL_CONTEXT_DEBUG_BIT_ARB : 0, 0 };
				rc_ = create(dc_, nullptr, attrs);
				if (rc_ != nullptr)
					break;
			}
		}
		wglMakeCurrent(nullptr, nullptr);
		if (rc_ == nullptr)
			rc_ = boot; // a legacy context: the caps below will say how little it can do
		else
			wglDeleteContext(boot);
		if (!wglMakeCurrent(dc_, rc_))
			return fail(err, "could not make the OpenGL context current");
		const HMODULE gl32 = opengl32_module();
		const auto get = [&](const char *name) -> void * {
			void *p = reinterpret_cast<void *>(wglGetProcAddress(name));
			if (p == nullptr || p == reinterpret_cast<void *>(1) || p == reinterpret_cast<void *>(2) || p == reinterpret_cast<void *>(3) || p == reinterpret_cast<void *>(-1))
				p = reinterpret_cast<void *>(GetProcAddress(gl32, name));
			return p;
		};
		missing_.clear();
#define N3D_IRIS_LOAD(type, name)                         \
	name = reinterpret_cast<type>(get(#name));            \
	if (name == nullptr)                                  \
		missing_.push_back(#name);
		N3D_IRIS_GL_FUNCS(N3D_IRIS_LOAD)
#undef N3D_IRIS_LOAD
		wglDXOpenDeviceNV_ = reinterpret_cast<PFNWGLDXOPENDEVICENVPROC>(get("wglDXOpenDeviceNV"));
		wglDXCloseDeviceNV_ = reinterpret_cast<PFNWGLDXCLOSEDEVICENVPROC>(get("wglDXCloseDeviceNV"));
		wglDXRegisterObjectNV_ = reinterpret_cast<PFNWGLDXREGISTEROBJECTNVPROC>(get("wglDXRegisterObjectNV"));
		wglDXUnregisterObjectNV_ = reinterpret_cast<PFNWGLDXUNREGISTEROBJECTNVPROC>(get("wglDXUnregisterObjectNV"));
		wglDXLockObjectsNV_ = reinterpret_cast<PFNWGLDXLOCKOBJECTSNVPROC>(get("wglDXLockObjectsNV"));
		wglDXUnlockObjectsNV_ = reinterpret_cast<PFNWGLDXUNLOCKOBJECTSNVPROC>(get("wglDXUnlockObjectsNV"));
		read_caps();
		{
			std::string lacks;
			if (!has_what_is_needed(lacks))
			{
				err = "the OpenGL driver lacks what the shader-pack backend calls on every pack: " + lacks + " (OpenGL " + caps_.version + ")";
				return fail(err, nullptr);
			}
		}
		if (debug && glDebugMessageCallback != nullptr)
		{
			glEnable(GL_DEBUG_OUTPUT);
			glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
			glDebugMessageCallback(&GlContext::on_debug, this);
		}
		return true;
	}
	void close()
	{
		if (rc_ != nullptr)
		{
			wglMakeCurrent(nullptr, nullptr);
			wglDeleteContext(rc_);
			rc_ = nullptr;
		}
		if (dc_ != nullptr && wnd_ != nullptr)
			ReleaseDC(wnd_, dc_);
		dc_ = nullptr;
		if (wnd_ != nullptr)
			DestroyWindow(wnd_);
		wnd_ = nullptr;
	}
	bool current() const { return rc_ != nullptr && wglMakeCurrent(dc_, rc_); }
	const GlCaps &caps() const { return caps_; }
	// functions the driver does not have (a 3.3 context lacks the 4.x ones: the caps say so)
	const std::vector<std::string> &missing() const { return missing_; }
	// errors and warnings the driver reported (debug contexts), taken and cleared
	std::vector<std::string> take_messages()
	{
		std::vector<std::string> out;
		out.swap(messages_);
		return out;
	}

private:
	bool fail(std::string &err, const char *what)
	{
		if (what != nullptr)
			err = what;
		close();
		return false;
	}
	// Every entry point the runtime calls whatever the pack is (and the version or extension that
	// brings it) is there. The context falls back from 4.6 to 3.3, and wglGetProcAddress may hand out
	// a function the context's version does not have: a 4.0 context lacks glClearTexImage and
	// glCopyImageSubData, a 3.3 one glBlendFuncSeparatei, and calling them would crash the game
	// instead of refusing the pack. (What only some packs use is checked where it is used: compute,
	// images and storage buffers by the caps, glGetTextureSubImage only for debugging.)
	bool has_what_is_needed(std::string &lacks) const
	{
		const int v = caps_.major * 10 + caps_.minor;
		const auto ext = [&](const char *e) { return e != nullptr && caps_.extensions.count(e) != 0; };
		struct Need
		{
			const char *name;
			const void *fn;
			int version;
			const char *ext;
		};
#define N3D_IRIS_NEED(name, ver, ex) { #name, reinterpret_cast<const void *>(name), ver, ex }
		const Need needs[] = {
			N3D_IRIS_NEED(glClearTexImage, 44, "GL_ARB_clear_texture"),
			N3D_IRIS_NEED(glCopyImageSubData, 43, "GL_ARB_copy_image"),
			N3D_IRIS_NEED(glBlendFuncSeparatei, 40, nullptr),
			N3D_IRIS_NEED(glEnablei, 30, nullptr),
			N3D_IRIS_NEED(glDisablei, 30, nullptr),
			N3D_IRIS_NEED(glGenSamplers, 33, "GL_ARB_sampler_objects"),
			N3D_IRIS_NEED(glDeleteSamplers, 33, "GL_ARB_sampler_objects"),
			N3D_IRIS_NEED(glBindSampler, 33, "GL_ARB_sampler_objects"),
			N3D_IRIS_NEED(glSamplerParameteri, 33, "GL_ARB_sampler_objects"),
			N3D_IRIS_NEED(glQueryCounter, 33, "GL_ARB_timer_query"),
			N3D_IRIS_NEED(glGetQueryObjectui64v, 33, "GL_ARB_timer_query"),
			N3D_IRIS_NEED(glFenceSync, 32, "GL_ARB_sync"),
			N3D_IRIS_NEED(glClientWaitSync, 32, "GL_ARB_sync"),
			N3D_IRIS_NEED(glDeleteSync, 32, "GL_ARB_sync"),
			N3D_IRIS_NEED(glGenVertexArrays, 30, nullptr),
			N3D_IRIS_NEED(glDeleteVertexArrays, 30, nullptr),
			N3D_IRIS_NEED(glBindVertexArray, 30, nullptr),
			N3D_IRIS_NEED(glVertexAttribIPointer, 30, nullptr),
			N3D_IRIS_NEED(glUniform1ui, 30, nullptr),
			N3D_IRIS_NEED(glGenerateMipmap, 30, nullptr),
			N3D_IRIS_NEED(glGenFramebuffers, 30, nullptr),
			N3D_IRIS_NEED(glDeleteFramebuffers, 30, nullptr),
			N3D_IRIS_NEED(glBindFramebuffer, 30, nullptr),
			N3D_IRIS_NEED(glFramebufferTexture2D, 30, nullptr),
			N3D_IRIS_NEED(glBlitFramebuffer, 30, nullptr),
			N3D_IRIS_NEED(glGetStringi, 30, nullptr),
			N3D_IRIS_NEED(glBindBufferBase, 30, nullptr),
			N3D_IRIS_NEED(glGetBufferSubData, 15, nullptr),
			N3D_IRIS_NEED(glGenBuffers, 15, nullptr),
			N3D_IRIS_NEED(glDeleteBuffers, 15, nullptr),
			N3D_IRIS_NEED(glBindBuffer, 15, nullptr),
			N3D_IRIS_NEED(glBufferData, 15, nullptr),
			N3D_IRIS_NEED(glBufferSubData, 15, nullptr),
			N3D_IRIS_NEED(glGenQueries, 15, nullptr),
			N3D_IRIS_NEED(glDeleteQueries, 15, nullptr),
			N3D_IRIS_NEED(glEnableVertexAttribArray, 20, nullptr),
			N3D_IRIS_NEED(glVertexAttribPointer, 20, nullptr),
			N3D_IRIS_NEED(glVertexAttrib4f, 20, nullptr),
			N3D_IRIS_NEED(glCreateShader, 20, nullptr),
			N3D_IRIS_NEED(glShaderSource, 20, nullptr),
			N3D_IRIS_NEED(glCompileShader, 20, nullptr),
			N3D_IRIS_NEED(glGetShaderiv, 20, nullptr),
			N3D_IRIS_NEED(glGetShaderInfoLog, 20, nullptr),
			N3D_IRIS_NEED(glDeleteShader, 20, nullptr),
			N3D_IRIS_NEED(glCreateProgram, 20, nullptr),
			N3D_IRIS_NEED(glAttachShader, 20, nullptr),
			N3D_IRIS_NEED(glLinkProgram, 20, nullptr),
			N3D_IRIS_NEED(glGetProgramiv, 20, nullptr),
			N3D_IRIS_NEED(glGetProgramInfoLog, 20, nullptr),
			N3D_IRIS_NEED(glUseProgram, 20, nullptr),
			N3D_IRIS_NEED(glDeleteProgram, 20, nullptr),
			N3D_IRIS_NEED(glBindAttribLocation, 20, nullptr),
			N3D_IRIS_NEED(glGetUniformLocation, 20, nullptr),
			N3D_IRIS_NEED(glGetActiveUniform, 20, nullptr),
			N3D_IRIS_NEED(glUniform1i, 20, nullptr),
			N3D_IRIS_NEED(glUniform2i, 20, nullptr),
			N3D_IRIS_NEED(glUniform3i, 20, nullptr),
			N3D_IRIS_NEED(glUniform4i, 20, nullptr),
			N3D_IRIS_NEED(glUniform1f, 20, nullptr),
			N3D_IRIS_NEED(glUniform2f, 20, nullptr),
			N3D_IRIS_NEED(glUniform3f, 20, nullptr),
			N3D_IRIS_NEED(glUniform4f, 20, nullptr),
			N3D_IRIS_NEED(glUniformMatrix3fv, 20, nullptr),
			N3D_IRIS_NEED(glUniformMatrix4fv, 20, nullptr),
			N3D_IRIS_NEED(glDrawBuffers, 20, nullptr),
			N3D_IRIS_NEED(glActiveTexture, 13, nullptr),
			N3D_IRIS_NEED(glClientActiveTexture, 13, nullptr),
			N3D_IRIS_NEED(glTexImage3D, 12, nullptr),
		};
#undef N3D_IRIS_NEED
		for (const Need &n : needs)
			if (n.fn == nullptr || (v < n.version && !ext(n.ext)))
				lacks += std::string(lacks.empty() ? "" : ", ") + n.name;
		return lacks.empty();
	}
	void read_caps()
	{
		GlCaps &c = caps_;
		const auto str = [](GLenum e) { const GLubyte *s = glGetString(e); return std::string(s != nullptr ? reinterpret_cast<const char *>(s) : ""); };
		c.vendor = str(GL_VENDOR);
		c.renderer = str(GL_RENDERER);
		c.version = str(GL_VERSION);
		c.glsl = str(GL_SHADING_LANGUAGE_VERSION);
		sscanf(c.version.c_str(), "%d.%d", &c.major, &c.minor);
		const int v = c.major * 10 + c.minor;
		GLint mask = 0;
		if (v >= 32)
			glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
		c.compatibility = v < 32 || (mask & GL_CONTEXT_COMPATIBILITY_PROFILE_BIT) != 0;
		c.geometry = v >= 32;
		c.tessellation = v >= 40;
		c.compute = v >= 43 && glDispatchCompute != nullptr && glMemoryBarrier != nullptr;
		c.ssbo = v >= 43 && glBindBufferBase != nullptr && glShaderStorageBlockBinding != nullptr;
		c.images = v >= 42 && glBindImageTexture != nullptr;
		// (all six or none: closing and unregistering are called as surely as opening and registering)
		c.dx_interop = wglDXOpenDeviceNV_ != nullptr && wglDXCloseDeviceNV_ != nullptr && wglDXRegisterObjectNV_ != nullptr && wglDXUnregisterObjectNV_ != nullptr &&
			wglDXLockObjectsNV_ != nullptr && wglDXUnlockObjectsNV_ != nullptr;
		if (glGetStringi != nullptr)
		{
			GLint n = 0;
			glGetIntegerv(GL_NUM_EXTENSIONS, &n);
			for (GLint i = 0; i < n; ++i)
				if (const GLubyte *e = glGetStringi(GL_EXTENSIONS, GLuint(i)))
					c.extensions.insert(reinterpret_cast<const char *>(e));
		}
		glGetIntegerv(GL_MAX_DRAW_BUFFERS, &c.max_draw_buffers);
		glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &c.max_color_attachments);
		glGetIntegerv(GL_MAX_TEXTURE_SIZE, &c.max_texture_size);
		if (c.images)
			glGetIntegerv(GL_MAX_IMAGE_UNITS, &c.max_image_units);
		if (c.ssbo)
			glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &c.max_ssbo_bindings);
		glGetError();
	}
	static void APIENTRY on_debug(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *message, const void *user) noexcept
	{
		(void)source; (void)id; (void)length;
		if (severity == GL_DEBUG_SEVERITY_NOTIFICATION)
			return;
		auto *self = const_cast<GlContext *>(static_cast<const GlContext *>(user));
		// (called from inside the driver: nothing may be thrown through it)
		try
		{
			if (self->messages_.size() < 200)
				self->messages_.push_back(std::string(type == GL_DEBUG_TYPE_ERROR ? "GL error: " : "GL: ") + (message != nullptr ? message : "") + (gl_step.empty() ? "" : " [" + gl_step + "]"));
		}
		catch (...)
		{
		}
	}

	HWND wnd_ = nullptr;
	HDC dc_ = nullptr;
	HGLRC rc_ = nullptr;
	GlCaps caps_;
	std::vector<std::string> missing_;
	std::vector<std::string> messages_;
};
} // namespace n3d::iris
