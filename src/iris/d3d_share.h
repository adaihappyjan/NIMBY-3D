// Handing the shader-pack backend's picture to a Direct3D 11 device without the CPU: a D3D11
// texture registered with the OpenGL context (WGL_NV_DX_interop2), filled on the GPU by a copy
// while it is locked to OpenGL, then released back to D3D11. Both APIs must be on the same
// adapter: that is checked by the adapter's LUID where the driver says it (GL_EXT_memory_object),
// and wglDXOpenDeviceNV refuses a device on another adapter anyway.
//
// A resize registers a new texture; nothing is copied through system memory. What is not tested
// here: a lost device (the backend must then drop the share and fall back to the native renderer).
#pragma once
#include <cstring>
#include <d3d11.h>
#include <dxgi.h>

#include "gl.h"
#include "source.h" // narrow

namespace n3d::iris
{
class D3DShare
{
public:
	~D3DShare() { close(); }

	// `dev`: the D3D11 device the picture is for (the game's, in the add-on)
	bool open(ID3D11Device *dev, std::string &err)
	{
		close();
		// (all six: closing, unregistering and unlocking are called as surely as their counterparts)
		if (wglDXOpenDeviceNV_ == nullptr || wglDXCloseDeviceNV_ == nullptr || wglDXRegisterObjectNV_ == nullptr || wglDXUnregisterObjectNV_ == nullptr ||
			wglDXLockObjectsNV_ == nullptr || wglDXUnlockObjectsNV_ == nullptr)
		{
			err = "the OpenGL driver has no (complete) WGL_NV_DX_interop2: the picture cannot be shared without the CPU";
			return false;
		}
		dev_ = dev;
		dev_->AddRef();
		if (!same_adapter(err))
		{
			close();
			return false;
		}
		gl_dev_ = wglDXOpenDeviceNV_(dev_);
		if (gl_dev_ == nullptr)
		{
			err = "wglDXOpenDeviceNV refused the D3D11 device (another adapter, or the driver will not share)";
			close();
			return false;
		}
		return true;
	}
	// `gl`: the OpenGL context is current. Without it only the D3D11 side is released: the GL and
	// interop calls need the context (and deleting the context drops what it held of them).
	void close(bool gl = true)
	{
		release_texture(gl);
		if (gl && gl_dev_ != nullptr && wglDXCloseDeviceNV_ != nullptr)
			wglDXCloseDeviceNV_(gl_dev_);
		gl_dev_ = nullptr;
		if (dev_ != nullptr)
			dev_->Release();
		dev_ = nullptr;
	}
	// a shared texture of this size (a new one when the size changes)
	bool resize(int w, int h, std::string &err)
	{
		if (w == w_ && h == h_ && tex_ != nullptr)
			return true;
		release_texture();
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = UINT(w);
		td.Height = UINT(h);
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex_)))
		{
			err = "D3D11 could not create the " + std::to_string(w) + "x" + std::to_string(h) + " texture to share";
			return false;
		}
		glGenTextures(1, &gl_tex_);
		gl_obj_ = wglDXRegisterObjectNV_(gl_dev_, tex_, gl_tex_, GL_TEXTURE_2D, WGL_ACCESS_WRITE_DISCARD_NV);
		if (gl_obj_ == nullptr)
		{
			err = "wglDXRegisterObjectNV refused the texture";
			release_texture();
			return false;
		}
		// the framebuffers the picture is copied through, made once for this texture: the shared texture
		// drawn into, and one the picture is read from (attached at each publish: the runtime may have
		// made a new picture texture under the old name)
		glGenFramebuffers(1, &fbo_);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl_tex_, 0);
		const GLenum att = GL_COLOR_ATTACHMENT0;
		glDrawBuffers(1, &att);
		glGenFramebuffers(1, &src_fbo_);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo_);
		glReadBuffer(GL_COLOR_ATTACHMENT0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		w_ = w;
		h_ = h;
		++registrations;
		return true;
	}
	// The picture (an RGBA8 GL texture of the same size) into the shared texture. When this returns,
	// the texture is D3D11's again and holds the picture once the GL commands before have run (the
	// unlock orders them before D3D11's use of it).
	bool publish(GLuint picture, std::string &err)
	{
		if (gl_obj_ == nullptr)
		{
			err = "nothing to publish into";
			return false;
		}
		if (!wglDXLockObjectsNV_(gl_dev_, 1, &gl_obj_))
		{
			err = "wglDXLockObjectsNV failed";
			return false;
		}
		// D3D11's top row is first; GL's is last: the copy turns it over. (Framebuffer 0 is bound after:
		// nothing of the backend's relies on a binding across frames.)
		glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo_);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_);
		glBlitFramebuffer(0, 0, w_, h_, 0, h_, w_, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		wglDXUnlockObjectsNV_(gl_dev_, 1, &gl_obj_);
		return true;
	}
	ID3D11Texture2D *texture() const { return tex_; }
	HANDLE device() const { return gl_dev_; } // (for registering more of the device's resources)
	std::string adapter;      // the D3D11 device's adapter
	bool luid_checked = false; // the adapter's identity was compared with OpenGL's
	int registrations = 0;

private:
	bool same_adapter(std::string &err)
	{
		IDXGIDevice *dx = nullptr;
		IDXGIAdapter *ad = nullptr;
		DXGI_ADAPTER_DESC desc = {};
		if (SUCCEEDED(dev_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)))
			ad->GetDesc(&desc);
		if (ad)
			ad->Release();
		if (dx)
			dx->Release();
		adapter = narrow(desc.Description);
		// OpenGL's adapter LUID (GL_EXT_memory_object_win32). Only from a driver that has the extension,
		// and only if the query raised no error: otherwise the bytes are not the LUID, and comparing
		// them refused sharing between what was one adapter. (wglDXOpenDeviceNV checks anyway.)
		bool has_ext = false;
		if (glGetStringi != nullptr)
		{
			GLint n = 0;
			glGetIntegerv(GL_NUM_EXTENSIONS, &n);
			for (GLint i = 0; i < n && !has_ext; ++i)
				if (const GLubyte *e = glGetStringi(GL_EXTENSIONS, GLuint(i)))
					has_ext = strcmp(reinterpret_cast<const char *>(e), "GL_EXT_memory_object_win32") == 0;
		}
		using GetUB = void(APIENTRY *)(GLenum, GLubyte *);
		const auto get_ub = reinterpret_cast<GetUB>(wglGetProcAddress("glGetUnsignedBytevEXT"));
		const uintptr_t fn = reinterpret_cast<uintptr_t>(get_ub);
		if (!has_ext || fn == 0 || fn <= 3 || fn == uintptr_t(-1))
			return true; // the driver does not say: wglDXOpenDeviceNV is the only check
		for (int k = 0; k < 16 && glGetError() != GL_NO_ERROR; ++k)
			;
		GLubyte luid[8] = {};
		get_ub(0x9599 /* GL_DEVICE_LUID_EXT */, luid);
		if (glGetError() != GL_NO_ERROR)
			return true;
		const uint8_t *d3d = reinterpret_cast<const uint8_t *>(&desc.AdapterLuid);
		luid_checked = true;
		if (memcmp(luid, d3d, 8) != 0)
		{
			err = "OpenGL and D3D11 are on different adapters (" + adapter + " for D3D11): sharing would go through the CPU";
			return false;
		}
		return true;
	}
	void release_texture(bool gl = true)
	{
		if (gl)
		{
			if (gl_obj_ != nullptr && wglDXUnregisterObjectNV_ != nullptr)
				wglDXUnregisterObjectNV_(gl_dev_, gl_obj_);
			if (gl_tex_)
				glDeleteTextures(1, &gl_tex_);
			for (GLuint *f : { &fbo_, &src_fbo_ })
				if (*f)
					glDeleteFramebuffers(1, f);
		}
		gl_obj_ = nullptr;
		gl_tex_ = fbo_ = src_fbo_ = 0;
		if (tex_ != nullptr)
			tex_->Release();
		tex_ = nullptr;
		w_ = h_ = 0;
	}

	ID3D11Device *dev_ = nullptr;
	HANDLE gl_dev_ = nullptr, gl_obj_ = nullptr;
	ID3D11Texture2D *tex_ = nullptr;
	GLuint gl_tex_ = 0, fbo_ = 0, src_fbo_ = 0;
	int w_ = 0, h_ = 0;
};
} // namespace n3d::iris
