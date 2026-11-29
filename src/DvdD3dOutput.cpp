#include "DvdFrameProbe.h"
#include "Disc360DvdSessionInternal.h"
#include <d3dx9.h>
#include <string.h>

namespace
{
    const char* kVs =
        "struct V { float4 p : POSITION; float2 uv : TEXCOORD0; };"
        "V main(V v) { return v; }";
    const char* kPs =
        "sampler2D ty : register(s0); sampler2D tu : register(s1);"
        "sampler2D tv : register(s2);"
        "float4 main(float2 uv : TEXCOORD0) : COLOR {"
        "float y = 1.16438 * (tex2D(ty, uv).r - 16.0/255.0);"
        "float u = tex2D(tu, uv).r - 128.0/255.0;"
        "float v = tex2D(tv, uv).r - 128.0/255.0;"
        "return float4(saturate(float3(y+1.59603*v,"
        "y-0.39176*u-0.81297*v,y+2.01723*u)),1); }";

    HRESULT UploadPlane(IDirect3DDevice9* device, const BYTE* data, unsigned stride,
                        unsigned width, unsigned height, IDirect3DTexture9** texture)
    {
        if (!*texture)
        {
            HRESULT hr = device->CreateTexture(width, height, 1, 0, D3DFMT_LIN_L8,
                                               D3DPOOL_DEFAULT, texture, NULL);
            if (FAILED(hr))
                return hr;
        }
        D3DLOCKED_RECT lock;
        HRESULT hr = (*texture)->LockRect(0, &lock, NULL, 0);
        if (FAILED(hr))
            return hr;
        bool ok = lock.Pitch >= (int)width;
        for (unsigned y = 0; ok && y < height; ++y)
            memcpy((BYTE*)lock.pBits + y * lock.Pitch, data + y * stride, width);
        hr = (*texture)->UnlockRect(0);
        return ok ? hr : E_FAIL;
    }
}

void DvdFrameProbe::ReleaseNativeVideo()
{
    for (auto& set : m_planes)
        for (auto& plane : set)
        {
            if (plane) plane->Release();
            plane = NULL;
        }
    if (m_decl) m_decl->Release();
    if (m_ps) m_ps->Release();
    if (m_vs) m_vs->Release();
    m_decl = NULL;
    m_ps = NULL;
    m_vs = NULL;
}

void DvdFrameProbe::ConfigureD3dOutput()
{
    m_upload = &DvdFrameProbe::LoadPlanes;
    m_releaseVideo = &DvdFrameProbe::ReleaseNativeVideo;
}

namespace
{
    void ReleaseDevice(IDirect3DDevice9* device)
    {
        device->Release();
    }

    void AttachD3d(disc360_dvd_session& session)
    {
        session.device->AddRef();
        session.frame.ConfigureD3dOutput();
        session.releaseDevice = ReleaseDevice;
    }
}

disc360_result disc360_dvd_session_open_d3d(IDirect3DDevice9* device, int32_t title, int32_t chapter,
    const disc360_dvd_pcm_output* audio, disc360_dvd_session** out)
{
    if (!device)
    {
        if (out) *out = NULL;
        return E_INVALIDARG;
    }
    return OpenDvdSession(title, chapter, NULL, NULL, audio, device, AttachD3d, out);
}

disc360_result disc360_dvd_session_draw(disc360_dvd_session* session, unsigned width, unsigned height)
{
    if (!session || !session->device || !width || !height) return E_INVALIDARG;
    if (session->status != S_OK) return session->status;
    return session->frame.Draw(session->device, width, height, session->displayMode);
}

HRESULT DvdFrameProbe::LoadPlanes(IDirect3DDevice9* device, unsigned width, unsigned height,
                                  const BYTE* const planes[3], unsigned stride)
{
    if (m_width && (width != m_width || height != m_height))
        return E_INVALIDARG;
    const unsigned next = m_decl ? (m_textureSet + 1) % 3 : 0;
    LARGE_INTEGER start, waited, finish;
    QueryPerformanceCounter(&start);
    for (unsigned i = 0; i < 3; ++i)
        if (m_planes[next][i])
            m_planes[next][i]->BlockUntilNotBusy();
    QueryPerformanceCounter(&waited);
    m_gpuWaitTicks += waited.QuadPart - start.QuadPart;
    for (unsigned i = 0; i < 3; ++i)
    {
        HRESULT hr = UploadPlane(device, planes[i], i ? (stride + 1) / 2 : stride,
                                  i ? (width + 1) / 2 : width,
                                  i ? (height + 1) / 2 : height, &m_planes[next][i]);
        if (FAILED(hr))
            return hr;
    }
    QueryPerformanceCounter(&finish);
    m_uploadTicks += finish.QuadPart - waited.QuadPart;
    m_textureSet = next;
    m_width = width;
    m_height = height;
    if (m_decl)
        return S_OK;
    ID3DXBuffer* code = NULL;
    HRESULT hr = D3DXCompileShader(kVs, (UINT)strlen(kVs), NULL, NULL, "main",
                                   "vs_3_0", 0, &code, NULL, NULL);
    if (FAILED(hr))
        return hr;
    hr = device->CreateVertexShader((const DWORD*)code->GetBufferPointer(), &m_vs);
    code->Release();
    if (FAILED(hr))
        return hr;
    hr = D3DXCompileShader(kPs, (UINT)strlen(kPs), NULL, NULL, "main",
                           "ps_3_0", 0, &code, NULL, NULL);
    if (FAILED(hr))
        return hr;
    hr = device->CreatePixelShader((const DWORD*)code->GetBufferPointer(), &m_ps);
    code->Release();
    if (FAILED(hr))
        return hr;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
        D3DDECL_END()
    };
    return device->CreateVertexDeclaration(elements, &m_decl);
}
HRESULT DvdFrameProbe::Draw(IDirect3DDevice9* device, unsigned width, unsigned height,
                            unsigned displayMode) const
{
    float x, y, u, v;
    DisplayGeometry(width, height, displayMode, x, y, u, v);
    const float vertices[][6] = {
        {-x,  y, 0, 1, u, v}, {x,  y, 0, 1, 1-u, v},
        {-x, -y, 0, 1, u, 1-v}, {x, -y, 0, 1, 1-u, 1-v}
    };
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetVertexDeclaration(m_decl);
    device->SetVertexShader(m_vs);
    device->SetPixelShader(m_ps);
    for (unsigned i = 0; i < 3; ++i)
    {
        device->SetTexture(i, m_planes[m_textureSet][i]);
        device->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        device->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    }
    return device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(vertices[0]));
}
