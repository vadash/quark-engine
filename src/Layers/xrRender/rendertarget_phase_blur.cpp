#include "stdafx.h"
#include "../xrRenderPC_R4/upscaler.h"


IC bool SortLights(const light* i, const light* j)
{
	if (i->sss_priority != j->sss_priority)
		return i->sss_priority < j->sss_priority;
	return i->distance < j->distance;
}

static u32 upload_screen_quad(float w, float h, u32 color, u32 stride)
{
	u32 offset;
	auto* vertices = (FVF::TL*)RCache.Vertex.Lock(4, stride, offset);
	vertices[0].set(0, h, EPS_S, 1.f, color, 0.f, 1.f);
	vertices[1].set(0, 0, EPS_S, 1.f, color, 0.f, 0.f);
	vertices[2].set(w, h, EPS_S, 1.f, color, 1.f, 1.f);
	vertices[3].set(w, 0, EPS_S, 1.f, color, 1.f, 0.f);
	RCache.Vertex.Unlock(4, stride);
	return offset;
}

void CRenderTarget::phase_blur()
{
	PIX_EVENT(phase_blur);
	const ref_shader& blurShader = pp_source_is_generic() ? s_blur_pp : s_blur;
	const auto blur_pair = [&](const ref_rt& horizontal, const ref_rt& vertical, float scale, u32 element)
	{
		const float w = float(Device.dwWidth) * scale;
		const float h = float(Device.dwHeight) * scale;
		const u32 offset = upload_screen_quad(w, h, color_rgba(0, 0, 0, 255), g_combine->vb_stride);
		for (u32 pass = 0; pass < 2; ++pass)
		{
			u_setrt(pass == 0 ? horizontal : vertical, 0, 0, 0);
			RCache.set_CullMode(CULL_NONE);
			RCache.set_Stencil(FALSE);
			RCache.set_Element(blurShader->E[element + pass]);
			RCache.set_c("blur_params", pass == 0 ? 1.f : 0.f, pass == 0 ? 0.f : 1.f, w, h);
			RCache.set_Geometry(g_combine);
			RCache.Render(D3DPT_TRIANGLELIST, offset, 0, 4, 0, 2);
		}
	};

	blur_pair(rt_blur_h_2, rt_blur_2, 0.5f, 0);
	blur_pair(rt_blur_h_4, rt_blur_4, 0.25f, 2);
	blur_pair(rt_blur_h_8, rt_blur_8, 0.125f, 4);
}

void CRenderTarget::phase_ssfx_ssr()
{
	PIX_EVENT(phase_ssfx_ssr);
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(upscaler::width());
	float h = float(upscaler::height());

	float ScaleFactor = std::min(std::max(ps_ssfx_ssr.x, 1.0f), 2.0f);

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);


	// GLOSS /////////////////////////////////////////////////////////////////
	u_setrt(rt_ssfx_temp3, 0, 0, HW.pBaseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_ssr->E[5]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////

	p1.set(1.0f / ScaleFactor, 1.0f / ScaleFactor);

	// Fill VB
	float scale_X = w / ScaleFactor;
	float scale_Y = h / ScaleFactor;

	// SSR ///////////////////////////////////////////////////////////
	u_setrt(rt_ssfx, 0, 0, HW.pBaseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	if (ScaleFactor > 1.0f)
		set_viewport_size(HW.pContext, scale_X, scale_Y);

	//Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	//Set pass
	RCache.set_Element(s_ssfx_ssr->E[0]);
	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	RCache.set_c("cam_pos", ::Random.randF(-1.0, 1.0), ::Random.randF(-1.0, 1.0), 0.0f, 0.0f);

	RCache.set_c("ssr_setup", ps_ssfx_ssr);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	// Preserve only the SSR viewport. Both resources are single-sampled; copying the untouched
	// remainder of the full-resolution texture only wastes GPU memory bandwidth.
	D3D11_BOX ssrCopyBox = {};
	ssrCopyBox.right = (UINT)clampr(iCeil(scale_X), 1, (int)upscaler::width());
	ssrCopyBox.bottom = (UINT)clampr(iCeil(scale_Y), 1, (int)upscaler::height());
	ssrCopyBox.back = 1;
	HW.pContext->CopySubresourceRegion(rt_ssfx_ssr->pSurface, 0, 0, 0, 0,
		rt_ssfx->pSurface, 0, &ssrCopyBox);

	// Disable/Enable Blur if the value is <= 0
	//if (ps_ssfx_ssr.y > 0 || ps_ssfx_ssr.x > 1.0)
	{
		// BLUR PHASE 1 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp, 0, 0, HW.pBaseZB);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_ssr->E[1]);
		RCache.set_c("blur_params", 1.0, 0.0, scale_X, scale_Y);
		RCache.set_c("ssr_setup", ps_ssfx_ssr);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


		// BLUR PHASE 2 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp2, 0, 0, HW.pBaseZB);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_ssr->E[2]);
		RCache.set_c("blur_params", 0.0, 1.0, w, h);
		RCache.set_c("ssr_setup", ps_ssfx_ssr);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// COMBINE //////////////////////////////////////////////////////////
	// Reset Viewport
	if (ScaleFactor > 1.0f)
		set_viewport_size(HW.pContext, w, h);

	p1.set(1.0f, 1.0f);

	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
	else
		u_setrt(rt_Generic_0_r, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_ssr->E[3]);
	RCache.set_c("ssr_setup", ps_ssfx_ssr);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
};

void CRenderTarget::phase_ssfx_volumetric_blur()
{

	// Be careful and clear the buffer ( rt_Generic_2 contain unspeakable stuff if no volumetric is written )
	if (!m_bHasActiveVolumetric)
	{
		FLOAT ColorRGBA[4] = { 0.0, 0.0, 0.0, 0.0 };
		HW.pContext->ClearRenderTargetView(rt_Generic_2->pRT, ColorRGBA);
	}

	if (!m_bHasActiveVolumetric_spot)
	{
		FLOAT ColorRGBA[4] = { 0.0, 0.0, 0.0, 0.0 };
		HW.pContext->ClearRenderTargetView(rt_ssfx_volumetric->pRT, ColorRGBA);
		return;
	}

	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	FVF::TL* pv;
	float w = float(upscaler::width());
	float h = float(upscaler::height());

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	// Volumetric always at 1/8 res
	set_viewport_size(HW.pContext, w / 8, h / 8);

	ref_rt* rt_VolBlur[2] = { &rt_ssfx_volumetric_tmp, &rt_ssfx_volumetric };
	int pixelsize[4] = { 0, 1, 1, 2 }; // half pixel + pixelsize
	float pixelscale[4] = { 2.0f, 0.5f, 2.0f, 0.5f };

	// BLUR ///////////////////////////////////////////////////////////////////
	for (int b = 0; b < 4; b++)
	{
		u_setrt(*rt_VolBlur[b % 2], 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
		pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
		pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
		pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_volumetric_blur->E[b % 2]);
		RCache.set_c("blur_setup", w / 8, h / 8, pixelsize[b], pixelscale[b]);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// Restore Viewport
	set_viewport_size(HW.pContext, w, h);

	// COMBINE ////////////////////////////////////////////////////////////////
	u_setrt(rt_ssfx_accum, 0, 0, NULL);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_volumetric_blur->E[5]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	HW.pContext->CopyResource(rt_Generic_2->pSurface, rt_ssfx_accum->pSurface);
};

void CRenderTarget::phase_ssfx_water_blur()
{
	PIX_EVENT(phase_ssfx_water_blur);
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(upscaler::width());
	float h = float(upscaler::height());

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(0.5f, 0.5f);

	set_viewport_size(HW.pContext, w / 2, h / 2);

	if (ps_ssfx_water.y > 0)
	{
		// BLUR PHASE 1 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp2, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_water_blur->E[0]);
		RCache.set_c("blur_setup", 1, 0, 0, 2.0f / ps_ssfx_water.x);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

		// BLUR PHASE 2 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_water_blur->E[1]);
		RCache.set_c("blur_setup", 0, 1, 0, 1.0f);

		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
	else
	{
		D3D11_BOX waterCopyBox = {};
		waterCopyBox.right = (UINT)std::max(1, iCeil(w * 0.5f));
		waterCopyBox.bottom = (UINT)std::max(1, iCeil(h * 0.5f));
		waterCopyBox.back = 1;
		HW.pContext->CopySubresourceRegion(rt_ssfx_temp2->pSurface, 0, 0, 0, 0,
			rt_ssfx_temp->pSurface, 0, &waterCopyBox);

		u_setrt(rt_ssfx_temp, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_water_blur->E[2]);
		RCache.set_c("blur_setup", 0, 0, 0, 2.0f / ps_ssfx_water.x);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	set_viewport_size(HW.pContext, w, h);
	p1.set(1.0f, 1.0f);

};

void CRenderTarget::phase_ssfx_water_waves()
{
	PIX_EVENT(phase_ssfx_water_waves);
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	u32 w = upscaler::width();
	u32 h = upscaler::height();


	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	set_viewport_size(HW.pContext, 512, 512);

	u_setrt(rt_ssfx_water_waves, 0, 0, NULL);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_water_blur->E[5]);
	RCache.set_c("wind_setup", g_pGamePersistent->Environment().wind_anim.w, g_pGamePersistent->Environment().CurrentEnv->wind_velocity, 0, 0);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	set_viewport_size(HW.pContext, w, h);
};

void CRenderTarget::phase_ssfx_sss()
{
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(255, 255, 255, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(upscaler::width());
	float h = float(upscaler::height());

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	u_setrt(rt_ssfx, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss->E[0]);

	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	RCache.set_c("ssfx_sss", ps_ssfx_sss);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


	// BLUR
	u_setrt(rt_ssfx_temp, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss->E[1]);

	RCache.set_c("blur_setup", 0, 1, 0, 0);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


	// Final blur result is the temporal SSS history itself. The shader samples rt_ssfx_temp,
	// not rt_ssfx_sss, so rendering directly here avoids a full-resolution copy with identical output.
	u_setrt(rt_ssfx_sss, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss->E[2]);

	RCache.set_c("blur_setup", 1, 0, 2, 0);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

};

static bool update_sss_lights(light_Package& package, Fvector4 (&lights)[8])
{
	static light* slots[8] = {};
	static u32 next_refresh;
	static auto on_destroy = [](light* destroyed)
	{
		for (light*& slot : slots)
			if (slot == destroyed)
				slot = nullptr;
	};

	// Slot assignments persist between package refreshes.
	static xr_vector<light*> candidates;
	const bool refresh = Device.dwFrame > next_refresh;
	if (refresh)
	{
		next_refresh = Device.dwFrame + 2;
		candidates.clear();
		for (light* l : package.v_shadowed)
		{
			if (l->omnipart_num == 0 && l->range > 1.5f && l->distance < 800 && l->flags.bActive)
			{
				l->distance_lpos = Device.vCameraPosition.distance_to(l->position);
				l->sss_priority = l->distance_lpos <= l->range ? 0 : 1;
				candidates.push_back(l);
			}

			if (l->sss_refresh)
			{
				l->sss_refresh = false;
				int faces = 0;
				for (light* face : package.v_shadowed)
				{
					if (face->omipart_parent != l->omipart_parent)
						continue;
					face->sss_id = l->sss_id;
					if (++faces == 6)
						break;
				}
			}
		}

		std::sort(candidates.begin(), candidates.end(), SortLights);
		for (light* l : candidates)
		{
			int free_slot = -1;
			for (int i = 0; i < 8; ++i)
			{
				if (slots[i] == l)
				{
					free_slot = -1;
					break;
				}
				if (!slots[i])
					free_slot = i;
			}
			if (free_slot < 0)
				continue;

			slots[free_slot] = l;
			l->sss_id = free_slot;
			l->sss_on_light_destroy.bind(on_destroy);
			if (l->flags.type == IRender_Light::OMNIPART)
				l->sss_refresh = true;
		}
	}

	bool occupied = false;
	for (int i = 0; i < 8; ++i)
	{
		light*& l = slots[i];
		if (!l)
			continue;
		if (!refresh)
			l->distance_lpos = Device.vCameraPosition.distance_to(l->position);
		const float dist = l->distance_lpos;
		if (!l->flags.bActive || dist > l->range * 2.f ||
			(refresh && std::find(candidates.begin(), candidates.end(), l) == candidates.end()))
		{
			if (l->flags.type == IRender_Light::OMNIPART)
				l->sss_refresh = true;
			l->sss_id = -1;
			l->sss_on_light_destroy.clear();
			l = nullptr;
			continue;
		}

		occupied = true;
		Fvector pos;
		Device.mView.transform_tiny(pos, l->position);
		const float max_fade = 1.f - clampr((l->distance - 780) / -100, 0.f, 1.f);
		const float fade = 1.f - clampr((dist - l->range * 1.9f) / -(l->range / 2.f), 0.f, 1.f);
		lights[i].set(pos.x, pos.y, pos.z, std::max(max_fade, fade));
	}
	return occupied;
}

void CRenderTarget::clear_sss_ext()
{
	// Each channel multiplies a light's visibility. Both histories must restart fully lit.
	const FLOAT white[4] = {1.f, 1.f, 1.f, 1.f};
	HW.pContext->ClearRenderTargetView(rt_ssfx_sss_tmp->pRT, white);
	HW.pContext->ClearRenderTargetView(rt_ssfx_sss_ext->pRT, white);
	HW.pContext->ClearRenderTargetView(rt_ssfx_sss_ext2->pRT, white);
	m_sss_ext_active = false;
}

void CRenderTarget::phase_ssfx_sss_ext(light_Package& LP)
{
	Fvector4 lights[8] = {};
	if (ps_ssfx_sss_quality.w <= 0 || !update_sss_lights(LP, lights))
	{
		if (m_sss_ext_active)
			clear_sss_ext();
		return;
	}

	static shared_str strLights("lights_data");
	const u32 offset = upload_screen_quad(float(upscaler::width()), float(upscaler::height()),
		color_rgba(255, 255, 255, 255), g_combine->vb_stride);
	for (int group = 0; group < 2; ++group)
	{
		u_setrt(rt_ssfx_sss_tmp, nullptr, nullptr, nullptr);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);
		RCache.set_Element(s_ssfx_sss_ext->E[group]);
		RCache.set_c("m_current", Matrix_current);
		RCache.set_c("m_previous", Matrix_previous);
		RCache.set_c("ssfx_sss", ps_ssfx_sss);
		RCache.set_c("id_offset", group);
		RCache.set_ConstantData(strLights, 0, lights, sizeof(lights));
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, offset, 0, 4, 0, 2);

		const ref_rt& history = group == 0 ? rt_ssfx_sss_ext : rt_ssfx_sss_ext2;
		HW.pContext->CopyResource(history->pSurface, rt_ssfx_sss_tmp->pSurface);
	}

	u_setrt(rt_ssfx_sss_tmp, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_ssfx_sss_ext->E[2]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, offset, 0, 4, 0, 2);
	m_sss_ext_active = true;
}

void CRenderTarget::phase_ssfx_fog_scattering()
{
	PIX_EVENT(phase_ssfx_fog_scattering);
	u32 Offset = 0;
	Fvector2 p0, p1;

	u32 C = color_rgba(255, 255, 255, 255);
	float w = float(Device.dwWidth);
	float h = float(Device.dwHeight);

	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	FVF::TL* pv;

	ref_rt* rt_Blur[2] = {&rt_blur_4, &rt_blur_2};
	
	for (int blurp = 0; blurp < 2; blurp++)
	{
		int SampleScale = 1 << (2 - blurp); // 0 = 4 -> 1 = 2

		set_viewport_size(HW.pContext, w / SampleScale, h / SampleScale);

		u_setrt(*rt_Blur[blurp], 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
		pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
		pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
		pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element((pp_source_is_generic() ? s_ssfx_fog_scattering_pp : s_ssfx_fog_scattering)->E[2 + blurp]);
		RCache.set_c("blur_setup", w / SampleScale, h / SampleScale, 0, 0);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	set_viewport_size(HW.pContext, w, h);

	const ref_rt& dest_rt = pp_target();

	// Fog Scattering
	u_setrt(dest_rt, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element((pp_source_is_generic() ? s_ssfx_fog_scattering_pp : s_ssfx_fog_scattering)->E[0]);
	RCache.set_c("ssfx_scattering_setup", ps_ssfx_fog_scattering,0,0,0);

	RCache.set_Geometry(g_combine);

	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	pp_swap();

}

void CRenderTarget::phase_ssfx_motion_blur()
{
	PIX_EVENT(phase_ssfx_motion_blur);
	u32 Offset = 0;
	Fvector2 p0, p1;

	u32 C = color_rgba(255, 255, 255, 255);
	float w = float(Device.dwWidth);
	float h = float(Device.dwHeight);

	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	const ref_rt& dest_rt = pp_target();

	// Motion Blur
	u_setrt(dest_rt, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element((pp_source_is_generic() ? s_ssfx_motion_blur_pp : s_ssfx_motion_blur)->E[0]);

	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	pp_swap();
}
