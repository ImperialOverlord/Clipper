// d3dva_hevc.h - HEVC decoding on the GPU's own video decoder through Direct3D 11 (DXVA), without Windows' HEVC extension.
// Used when Windows has no HEVC decoder (the Microsoft Store's "HEVC Video Extensions" missing or blocked): the GPU decodes,
// Clipper parses the headers and keeps track of the reference pictures (hevc_parse.h), the frames come back to memory as NV12.
// The GPU's decoder is licensed through its driver, so nothing has to be installed.
#pragma once
#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <dxva.h>
#include "hevc_parse.h"

namespace gmf {

static const GUID kProfileHevcMain = {0x5b11d51b, 0x2f4c, 0x4452, {0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0}};   // D3D11_DECODER_PROFILE_HEVC_VLD_MAIN

struct DxvaHevc {
    std::wstring err, gpuName; int W = 0, H = 0; bool stopped = false;
    using FrameFn = std::function<bool(const uint8_t*, const uint8_t*, int, int64_t)>;
    ~DxvaHevc() { freeDecoder(); if (vctx) vctx->Release(); if (vdev) vdev->Release(); if (ctx) ctx->Release(); if (dev) dev->Release(); }

    // picks the GPU that decodes HEVC (the one with the most memory if several do); the decoder itself is made at the first SPS
    bool init(int w, int h) {
        W = w; H = h;
        IDXGIFactory1* f = nullptr; if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f)) || !f) { err = L"No graphics adapter."; return false; }
        uint64_t bestMem = 0;
        for (UINT a = 0;; a++) {
            IDXGIAdapter1* ad = nullptr; if (f->EnumAdapters1(a, &ad) != S_OK) break;
            DXGI_ADAPTER_DESC1 d{}; ad->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && (!dev || d.DedicatedVideoMemory > bestMem)) {
                ID3D11Device* dv = nullptr; ID3D11DeviceContext* cx = nullptr; ID3D11VideoDevice* vd = nullptr; BOOL ok = FALSE;
                if (makeDevice(ad, &dv, &cx) && SUCCEEDED(dv->QueryInterface(__uuidof(ID3D11VideoDevice), (void**)&vd)) && vd
                    && SUCCEEDED(vd->CheckVideoDecoderFormat(&kProfileHevcMain, DXGI_FORMAT_NV12, &ok)) && ok) {
                    if (vdev) vdev->Release(); if (ctx) ctx->Release(); if (dev) dev->Release();
                    dev = dv; ctx = cx; vdev = vd; bestMem = d.DedicatedVideoMemory; gpuName = d.Description; dv = nullptr; cx = nullptr; vd = nullptr;
                }
                if (vd) vd->Release(); if (cx) cx->Release(); if (dv) dv->Release();
            }
            ad->Release();
        }
        f->Release();
        if (!dev) { err = L"No GPU here can decode HEVC (and Windows' HEVC decoder isn't installed)."; return false; }
        if (FAILED(ctx->QueryInterface(__uuidof(ID3D11VideoContext), (void**)&vctx)) || !vctx) { err = L"The GPU's video decoder isn't available."; return false; }
        return true;
    }
    // one access unit (Annex B; parameter sets in-band or in front), time in ms
    bool push(const uint8_t* au, size_t n, int64_t tms, bool, const FrameFn& onFrame) {
        hevc::splitNals(au, n, nals);
        const hevc::Nal* firstVcl = nullptr; slices.clear();
        for (auto& x : nals) {
            if (x.n < 3) continue;
            if (x.type == hevc::NAL_SPS) { hevc::Bits b; b.load(x.p + 2, x.n - 2); hevc::Sps s; if (hevc::parseSps(b, s)) sps[s.id] = s; }
            else if (x.type == hevc::NAL_PPS) { hevc::Bits b; b.load(x.p + 2, x.n - 2); hevc::Pps p; if (hevc::parsePps(b, p)) pps[p.id] = p; }
            else if (x.type < 32) { if (!firstVcl) firstVcl = &x; slices.push_back(x); }
        }
        if (!firstVcl) return true;
        hevc::Bits b; b.load(firstVcl->p + 2, firstVcl->n - 2);
        hevc::Slice sh; if (!hevc::parseSlice(b, firstVcl->type, sps, pps, sh) || !sh.first) return true;   // not a picture start we can use: skip
        const hevc::Pps& pp = pps[sh.ppsId]; const hevc::Sps& sp = sps[pp.spsId];
        if (sp.chroma != 1 || sp.bitDepthY != 8 || sp.bitDepthC != 8) { err = L"Only 8-bit 4:2:0 HEVC can be decoded here (this clip is 10-bit or 4:2:2/4:4:4)."; return false; }
        if (!dec || sp.w != decW || sp.h != decH || sp.maxDecPicBufMinus1 + 3 > nSurf) { if (!makeDecoder(sp)) return false; }
        hevc::PicRefs r;
        if (!dpb.begin(firstVcl->type, firstVcl->tid, sp, sh, r) || r.missingRef) return true;   // leading picture after a jump / broken refs: skipped
        if (!decode(sp, pp, sh, r)) return false;
        dpb.end(r);
        if (r.output) { if (!readBack(r.surface, tms)) return false; }
        return emit((size_t)std::max(0, sp.maxNumReorder), onFrame);   // display order: by timestamp, once nothing earlier can come
    }
    bool drain(const FrameFn& onFrame) { return emit(0, onFrame); }
    void discard() { for (auto& o : q) pool.push_back(std::move(o.f)); q.clear(); dpb.jump(); }

private:
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11VideoDevice* vdev = nullptr; ID3D11VideoContext* vctx = nullptr;
    ID3D11VideoDecoder* dec = nullptr; ID3D11Texture2D* surf = nullptr; ID3D11Texture2D* stage = nullptr; std::vector<ID3D11VideoDecoderOutputView*> views;
    int nSurf = 0, decW = 0, decH = 0, surfH = 0; UINT feedback = 0;
    hevc::Sps sps[16]; hevc::Pps pps[64]; hevc::Dpb dpb;
    std::vector<hevc::Nal> nals, slices; std::vector<uint8_t> bs; std::vector<DXVA_Slice_HEVC_Short> sc;
    struct Out { int64_t t; std::vector<uint8_t> f; }; std::vector<Out> q; std::vector<std::vector<uint8_t>> pool;
    void freeDecoder() {
        for (auto v : views) if (v) v->Release(); views.clear();
        if (stage) { stage->Release(); stage = nullptr; } if (surf) { surf->Release(); surf = nullptr; } if (dec) { dec->Release(); dec = nullptr; }
    }
    bool makeDecoder(const hevc::Sps& sp) {
        freeDecoder();
        D3D11_VIDEO_DECODER_DESC dd{}; dd.Guid = kProfileHevcMain; dd.SampleWidth = (UINT)sp.w; dd.SampleHeight = (UINT)sp.h; dd.OutputFormat = DXGI_FORMAT_NV12;
        UINT nc = 0; D3D11_VIDEO_DECODER_CONFIG cfg{}; bool have = false;
        if (SUCCEEDED(vdev->GetVideoDecoderConfigCount(&dd, &nc)))
            for (UINT i = 0; i < nc && !have; i++) { D3D11_VIDEO_DECODER_CONFIG c{}; if (SUCCEEDED(vdev->GetVideoDecoderConfig(&dd, i, &c)) && c.ConfigBitstreamRaw == 1) { cfg = c; have = true; } }
        if (!have) { err = L"The GPU's HEVC decoder doesn't offer the standard (short slice) mode."; return false; }
        if (FAILED(vdev->CreateVideoDecoder(&dd, &cfg, &dec)) || !dec) { err = L"The GPU couldn't start its HEVC decoder for this size."; dec = nullptr; return false; }
        nSurf = std::max(4, std::min(20, sp.maxDecPicBufMinus1 + 3));   // references + the picture being decoded + one
        const UINT aw = ((UINT)sp.w + 127) & ~127u, ah = ((UINT)sp.h + 127) & ~127u;   // HEVC decoders want 128-aligned surfaces
        D3D11_TEXTURE2D_DESC td{}; td.Width = aw; td.Height = ah; td.MipLevels = 1; td.ArraySize = (UINT)nSurf; td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DECODER;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &surf)) || !surf) { err = L"Out of GPU memory (decoder surfaces)."; surf = nullptr; return false; }
        views.assign((size_t)nSurf, nullptr);
        for (int i = 0; i < nSurf; i++) {
            D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC vd{}; vd.DecodeProfile = kProfileHevcMain; vd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D; vd.Texture2D.ArraySlice = (UINT)i;
            if (FAILED(vdev->CreateVideoDecoderOutputView(surf, &vd, &views[(size_t)i]))) { err = L"The GPU's decoder refused its surfaces."; return false; }
        }
        D3D11_TEXTURE2D_DESC sd = td; sd.ArraySize = 1; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stage)) || !stage) { err = L"Out of memory (decoder readback)."; stage = nullptr; return false; }
        decW = sp.w; decH = sp.h; surfH = (int)ah;
        dpb.reset(nSurf);
        return true;
    }
    bool decode(const hevc::Sps& s, const hevc::Pps& p, const hevc::Slice& sh, const hevc::PicRefs& r) {
        DXVA_PicParams_HEVC pp; memset(&pp, 0, sizeof pp);
        pp.PicWidthInMinCbsY = (USHORT)(s.w >> s.log2MinCb); pp.PicHeightInMinCbsY = (USHORT)(s.h >> s.log2MinCb);
        pp.chroma_format_idc = (USHORT)s.chroma; pp.separate_colour_plane_flag = (USHORT)s.sepColour;
        pp.bit_depth_luma_minus8 = (USHORT)(s.bitDepthY - 8); pp.bit_depth_chroma_minus8 = (USHORT)(s.bitDepthC - 8);
        pp.log2_max_pic_order_cnt_lsb_minus4 = (USHORT)(s.log2MaxPocLsb - 4); pp.NoPicReorderingFlag = s.maxNumReorder == 0; pp.NoBiPredFlag = 0;
        pp.CurrPic.Index7Bits = (UCHAR)r.surface;
        pp.sps_max_dec_pic_buffering_minus1 = (UCHAR)s.maxDecPicBufMinus1;
        pp.log2_min_luma_coding_block_size_minus3 = (UCHAR)(s.log2MinCb - 3); pp.log2_diff_max_min_luma_coding_block_size = (UCHAR)s.log2DiffMaxMinCb;
        pp.log2_min_transform_block_size_minus2 = (UCHAR)(s.log2MinTb - 2); pp.log2_diff_max_min_transform_block_size = (UCHAR)s.log2DiffMaxMinTb;
        pp.max_transform_hierarchy_depth_inter = (UCHAR)s.maxThDepthInter; pp.max_transform_hierarchy_depth_intra = (UCHAR)s.maxThDepthIntra;
        pp.num_short_term_ref_pic_sets = (UCHAR)s.rps.size(); pp.num_long_term_ref_pics_sps = (UCHAR)s.numLtSps;
        pp.num_ref_idx_l0_default_active_minus1 = (UCHAR)p.numRefL0; pp.num_ref_idx_l1_default_active_minus1 = (UCHAR)p.numRefL1;
        pp.init_qp_minus26 = (CHAR)p.initQp;
        pp.ucNumDeltaPocsOfRefRpsIdx = sh.stSpsFlag ? 0 : (UCHAR)sh.refNumDelta;
        pp.wNumBitsForShortTermRPSInSlice = sh.stSpsFlag ? 0 : (USHORT)sh.stBits;
        pp.scaling_list_enabled_flag = (UINT32)s.scalingEnabled; pp.amp_enabled_flag = (UINT32)s.amp; pp.sample_adaptive_offset_enabled_flag = (UINT32)s.sao;
        pp.pcm_enabled_flag = (UINT32)s.pcm;
        if (s.pcm) { pp.pcm_sample_bit_depth_luma_minus1 = (UINT32)(s.pcmBitY - 1); pp.pcm_sample_bit_depth_chroma_minus1 = (UINT32)(s.pcmBitC - 1);
                     pp.log2_min_pcm_luma_coding_block_size_minus3 = (UINT32)(s.log2MinPcm - 3); pp.log2_diff_max_min_pcm_luma_coding_block_size = (UINT32)s.log2DiffPcm;
                     pp.pcm_loop_filter_disabled_flag = (UINT32)s.pcmLoopFilterDisabled; }
        pp.long_term_ref_pics_present_flag = (UINT32)s.ltPresent; pp.sps_temporal_mvp_enabled_flag = (UINT32)s.tmvp; pp.strong_intra_smoothing_enabled_flag = (UINT32)s.strongIntra;
        pp.dependent_slice_segments_enabled_flag = (UINT32)p.depSlices; pp.output_flag_present_flag = (UINT32)p.outputFlagPresent; pp.num_extra_slice_header_bits = (UINT32)p.extraBits;
        pp.sign_data_hiding_enabled_flag = (UINT32)p.signHiding; pp.cabac_init_present_flag = (UINT32)p.cabacInit;
        pp.constrained_intra_pred_flag = (UINT32)p.constrIntra; pp.transform_skip_enabled_flag = (UINT32)p.tsEnabled; pp.cu_qp_delta_enabled_flag = (UINT32)p.cuQpDelta;
        pp.pps_slice_chroma_qp_offsets_present_flag = (UINT32)p.sliceChromaQp; pp.weighted_pred_flag = (UINT32)p.wp; pp.weighted_bipred_flag = (UINT32)p.wbp;
        pp.transquant_bypass_enabled_flag = (UINT32)p.tqBypass; pp.tiles_enabled_flag = (UINT32)p.tiles; pp.entropy_coding_sync_enabled_flag = (UINT32)p.wpp;
        pp.uniform_spacing_flag = (UINT32)(p.tiles ? p.uniform : 0); pp.loop_filter_across_tiles_enabled_flag = (UINT32)p.lfTiles;
        pp.pps_loop_filter_across_slices_enabled_flag = (UINT32)p.lfSlices; pp.deblocking_filter_override_enabled_flag = (UINT32)p.dbOverride;
        pp.pps_deblocking_filter_disabled_flag = (UINT32)p.dbDisabled; pp.lists_modification_present_flag = (UINT32)p.listsMod;
        pp.slice_segment_header_extension_present_flag = (UINT32)p.sliceExt;
        pp.IrapPicFlag = r.irap; pp.IdrPicFlag = r.idr; pp.IntraPicFlag = r.irap;   // (keyframes: intra for sure)
        pp.pps_cb_qp_offset = (CHAR)p.cbOff; pp.pps_cr_qp_offset = (CHAR)p.crOff;
        if (p.tiles) { pp.num_tile_columns_minus1 = (UCHAR)p.tileCols; pp.num_tile_rows_minus1 = (UCHAR)p.tileRows;
                       if (!p.uniform) { for (int i = 0; i < p.tileCols && i < 19; i++) pp.column_width_minus1[i] = p.colW[i]; for (int i = 0; i < p.tileRows && i < 21; i++) pp.row_height_minus1[i] = p.rowH[i]; } }
        pp.diff_cu_qp_delta_depth = (UCHAR)p.diffCuQpDepth; pp.pps_beta_offset_div2 = (CHAR)p.beta; pp.pps_tc_offset_div2 = (CHAR)p.tc;
        pp.log2_parallel_merge_level_minus2 = (UCHAR)p.log2PmlMinus2;
        pp.CurrPicOrderCntVal = r.poc;
        for (int i = 0; i < 15; i++) {
            if (i < (int)r.refs.size()) { pp.RefPicList[i].Index7Bits = (UCHAR)r.refs[(size_t)i].surface; pp.RefPicList[i].AssociatedFlag = r.refs[(size_t)i].lt ? 1 : 0; pp.PicOrderCntValList[i] = r.refs[(size_t)i].poc; }
            else { pp.RefPicList[i].bPicEntry = 0xFF; pp.PicOrderCntValList[i] = 0; }
        }
        for (int i = 0; i < 8; i++) { pp.RefPicSetStCurrBefore[i] = r.stBefore[i] < 0 ? 0xFF : (UCHAR)r.stBefore[i]; pp.RefPicSetStCurrAfter[i] = r.stAfter[i] < 0 ? 0xFF : (UCHAR)r.stAfter[i];
                                      pp.RefPicSetLtCurr[i] = r.ltCurr[i] < 0 ? 0xFF : (UCHAR)r.ltCurr[i]; }
        pp.StatusReportFeedbackNumber = ++feedback;
        DXVA_Qmatrix_HEVC qm; memset(&qm, 0, sizeof qm);
        if (s.scalingEnabled) {                                      // (coded order = DXVA's up-right diagonal order)
            const hevc::ScalingList& L = p.scalingPresent ? p.sl : s.sl;
            for (int m = 0; m < 6; m++) { memcpy(qm.ucScalingLists0[m], L.sl[0][m], 16); memcpy(qm.ucScalingLists1[m], L.sl[1][m], 64); memcpy(qm.ucScalingLists2[m], L.sl[2][m], 64); qm.ucScalingListDCCoefSizeID2[m] = L.dc[2][m]; }
            for (int m = 0; m < 2; m++) { memcpy(qm.ucScalingLists3[m], L.sl[3][m * 3], 64); qm.ucScalingListDCCoefSizeID3[m] = L.dc[3][m * 3]; }
        }
        // the slices, each with a 3-byte start code, padded to 128 bytes (the padding counts to the last slice)
        bs.clear(); sc.clear();
        for (auto& x : slices) { DXVA_Slice_HEVC_Short e{}; e.BSNALunitDataLocation = (UINT)bs.size(); bs.insert(bs.end(), {0, 0, 1}); bs.insert(bs.end(), x.p, x.p + x.n); e.SliceBytesInBuffer = (UINT)(bs.size() - e.BSNALunitDataLocation); sc.push_back(e); }
        const size_t pad = (128 - (bs.size() & 127)) & 127; bs.insert(bs.end(), pad, 0); sc.back().SliceBytesInBuffer += (UINT)pad;
        HRESULT hr;
        for (int tries = 0; (hr = vctx->DecoderBeginFrame(dec, views[(size_t)r.surface], 0, nullptr)) == E_PENDING && tries < 2000; tries++) Sleep(1);
        if (FAILED(hr)) { err = L"The GPU's HEVC decoder didn't start a frame."; return false; }
        auto put = [&](D3D11_VIDEO_DECODER_BUFFER_TYPE t, const void* d, UINT n) -> bool {
            void* p2 = nullptr; UINT cap = 0;
            if (FAILED(vctx->GetDecoderBuffer(dec, t, &cap, &p2)) || !p2) return false;
            const bool fits = cap >= n; if (fits) memcpy(p2, d, n);
            vctx->ReleaseDecoderBuffer(dec, t);
            return fits;
        };
        D3D11_VIDEO_DECODER_BUFFER_DESC bd[4]; memset(bd, 0, sizeof bd); UINT nb = 0;
        bool ok = put(D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &pp, sizeof pp);
        bd[nb].BufferType = D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS; bd[nb++].DataSize = sizeof pp;
        if (ok && s.scalingEnabled) { ok = put(D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &qm, sizeof qm); bd[nb].BufferType = D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX; bd[nb++].DataSize = sizeof qm; }
        if (ok) { ok = put(D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, sc.data(), (UINT)(sc.size() * sizeof(DXVA_Slice_HEVC_Short))); bd[nb].BufferType = D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL; bd[nb++].DataSize = (UINT)(sc.size() * sizeof(DXVA_Slice_HEVC_Short)); }
        if (ok) { ok = put(D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, bs.data(), (UINT)bs.size()); bd[nb].BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM; bd[nb++].DataSize = (UINT)bs.size(); }
        if (ok) ok = SUCCEEDED(vctx->SubmitDecoderBuffers(dec, nb, bd));
        const bool ended = SUCCEEDED(vctx->DecoderEndFrame(dec));
        if (!ok || !ended) { err = L"The GPU's HEVC decoder refused a frame."; return false; }
        return true;
    }
    bool readBack(int surface, int64_t tms) {
        ctx->CopySubresourceRegion(stage, 0, 0, 0, 0, surf, D3D11CalcSubresource(0, (UINT)surface, 1), nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(stage, 0, D3D11_MAP_READ, 0, &m))) { err = L"Couldn't read a decoded picture back from the GPU."; return false; }
        Out o; o.t = tms; if (!pool.empty()) { o.f = std::move(pool.back()); pool.pop_back(); }
        o.f.resize((size_t)W * H * 3 / 2);
        const int cw = std::min(W, decW), ch = std::min(H, decH);
        const uint8_t* y = (const uint8_t*)m.pData; const uint8_t* uv = y + (size_t)m.RowPitch * surfH;
        for (int r = 0; r < ch; r++) memcpy(o.f.data() + (size_t)r * W, y + (size_t)r * m.RowPitch, (size_t)cw);
        for (int r = 0; r < ch / 2; r++) memcpy(o.f.data() + (size_t)W * H + (size_t)r * W, uv + (size_t)r * m.RowPitch, (size_t)cw);
        ctx->Unmap(stage, 0);
        q.push_back(std::move(o));
        return true;
    }
    bool emit(size_t keep, const FrameFn& onFrame) {
        while (q.size() > keep) {
            size_t k = 0; for (size_t i = 1; i < q.size(); i++) if (q[i].t < q[k].t) k = i;
            Out o = std::move(q[k]); q.erase(q.begin() + (ptrdiff_t)k);
            if (!stopped && !onFrame(o.f.data(), o.f.data() + (size_t)W * H, W, o.t)) stopped = true;
            pool.push_back(std::move(o.f));
        }
        return true;
    }
};

}  // namespace gmf
#endif
