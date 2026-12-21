/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <dcomptypes.h>

#ifdef __cplusplus
struct IDCompositionAnimation;
struct IDCompositionTranslateTransform3D;
struct IDCompositionScaleTransform3D;
struct IDCompositionRotateTransform3D;
struct IDCompositionMatrixTransform3D;
struct IDCompositionGaussianBlurEffect;
struct IDCompositionBrightnessEffect;
struct IDCompositionColorMatrixEffect;
struct IDCompositionShadowEffect;
struct IDCompositionHueRotationEffect;
struct IDCompositionSaturationEffect;
struct IDCompositionTurbulenceEffect;
struct IDCompositionLinearTransferEffect;
struct IDCompositionTableTransferEffect;
struct IDCompositionCompositeEffect;
struct IDCompositionBlendEffect;
struct IDCompositionArithmeticCompositeEffect;
struct IDCompositionAffineTransform2DEffect;

/* MSVC reverses overloaded method slots in a COM vtable. */
#ifdef _MSC_VER
#define DCOMP_OVERLOAD(name, a, b) STDMETHOD(name)(a) PURE; STDMETHOD(name)(b) PURE
#else
#define DCOMP_OVERLOAD(name, a, b) STDMETHOD(name)(b) PURE; STDMETHOD(name)(a) PURE
#endif
#define DCOMP_PROPERTY(name) DCOMP_OVERLOAD(Set##name, float, IDCompositionAnimation *)

DEFINE_GUID(IID_IDCompositionSurface, 0xbb8a4953, 0x2c99, 0x4f5a, 0x96, 0xf5, 0x48, 0x19, 0x02, 0x7f, 0xa3, 0xac);
struct DECLSPEC_UUID("bb8a4953-2c99-4f5a-96f5-4819027fa3ac") IDCompositionSurface : public IUnknown
{
    STDMETHOD(BeginDraw)(const RECT *, REFIID, void **, POINT *) PURE;
    STDMETHOD(EndDraw)() PURE;
    STDMETHOD(SuspendDraw)() PURE;
    STDMETHOD(ResumeDraw)() PURE;
    STDMETHOD(Scroll)(const RECT *, const RECT *, int, int) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionSurface, 0xbb8a4953, 0x2c99, 0x4f5a, 0x96, 0xf5, 0x48, 0x19, 0x02, 0x7f, 0xa3, 0xac)
#endif

DEFINE_GUID(IID_IDCompositionVirtualSurface, 0xae471c51, 0x5f53, 0x4a24, 0x8d, 0x3e, 0xd0, 0xc3, 0x9c, 0x30, 0xb3, 0xf0);
struct DECLSPEC_UUID("ae471c51-5f53-4a24-8d3e-d0c39c30b3f0") IDCompositionVirtualSurface : public IDCompositionSurface
{
    STDMETHOD(Resize)(UINT, UINT) PURE;
    STDMETHOD(Trim)(const RECT *, UINT) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionVirtualSurface, 0xae471c51, 0x5f53, 0x4a24, 0x8d, 0x3e, 0xd0, 0xc3, 0x9c, 0x30, 0xb3, 0xf0)
#endif

DEFINE_GUID(IID_IDCompositionEffect, 0xec81b08f, 0xbfcb, 0x4e8d, 0xb1, 0x93, 0xa9, 0x15, 0x58, 0x79, 0x99, 0xe8);
struct DECLSPEC_UUID("ec81b08f-bfcb-4e8d-b193-a915587999e8") IDCompositionEffect : public IUnknown
{
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionEffect, 0xec81b08f, 0xbfcb, 0x4e8d, 0xb1, 0x93, 0xa9, 0x15, 0x58, 0x79, 0x99, 0xe8)
#endif

DEFINE_GUID(IID_IDCompositionTransform3D, 0x71185722, 0x246b, 0x41f2, 0xaa, 0xd1, 0x04, 0x43, 0xf7, 0xf4, 0xbf, 0xc2);
struct DECLSPEC_UUID("71185722-246b-41f2-aad1-0443f7f4bfc2") IDCompositionTransform3D : public IDCompositionEffect
{
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionTransform3D, 0x71185722, 0x246b, 0x41f2, 0xaa, 0xd1, 0x04, 0x43, 0xf7, 0xf4, 0xbf, 0xc2)
#endif

DEFINE_GUID(IID_IDCompositionTransform, 0xfd55faa7, 0x37e0, 0x4c20, 0x95, 0xd2, 0x9b, 0xe4, 0x5b, 0xc3, 0x3f, 0x55);
struct DECLSPEC_UUID("fd55faa7-37e0-4c20-95d2-9be45bc33f55") IDCompositionTransform : public IDCompositionTransform3D
{
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionTransform, 0xfd55faa7, 0x37e0, 0x4c20, 0x95, 0xd2, 0x9b, 0xe4, 0x5b, 0xc3, 0x3f, 0x55)
#endif

DEFINE_GUID(IID_IDCompositionTranslateTransform, 0x06791122, 0xc6f0, 0x417d, 0x83, 0x23, 0x26, 0x9e, 0x98, 0x7f, 0x59, 0x54);
struct DECLSPEC_UUID("06791122-c6f0-417d-8323-269e987f5954") IDCompositionTranslateTransform : public IDCompositionTransform
{
    DCOMP_PROPERTY(OffsetX);
    DCOMP_PROPERTY(OffsetY);
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionTranslateTransform, 0x06791122, 0xc6f0, 0x417d, 0x83, 0x23, 0x26, 0x9e, 0x98, 0x7f, 0x59, 0x54)
#endif

DEFINE_GUID(IID_IDCompositionScaleTransform, 0x71fde914, 0x40ef, 0x45ef, 0xbd, 0x51, 0x68, 0xb0, 0x37, 0xc3, 0x39, 0xf9);
struct DECLSPEC_UUID("71fde914-40ef-45ef-bd51-68b037c339f9") IDCompositionScaleTransform : public IDCompositionTransform
{
    DCOMP_PROPERTY(ScaleX);
    DCOMP_PROPERTY(ScaleY);
    DCOMP_PROPERTY(CenterX);
    DCOMP_PROPERTY(CenterY);
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionScaleTransform, 0x71fde914, 0x40ef, 0x45ef, 0xbd, 0x51, 0x68, 0xb0, 0x37, 0xc3, 0x39, 0xf9)
#endif

DEFINE_GUID(IID_IDCompositionRotateTransform, 0x641ed83c, 0xae96, 0x46c5, 0x90, 0xdc, 0x32, 0x77, 0x4c, 0xc5, 0xc6, 0xd5);
struct DECLSPEC_UUID("641ed83c-ae96-46c5-90dc-32774cc5c6d5") IDCompositionRotateTransform : public IDCompositionTransform
{
    DCOMP_PROPERTY(Angle);
    DCOMP_PROPERTY(CenterX);
    DCOMP_PROPERTY(CenterY);
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionRotateTransform, 0x641ed83c, 0xae96, 0x46c5, 0x90, 0xdc, 0x32, 0x77, 0x4c, 0xc5, 0xc6, 0xd5)
#endif

DEFINE_GUID(IID_IDCompositionSkewTransform, 0xe57aa735, 0xdcdb, 0x4c72, 0x9c, 0x61, 0x05, 0x91, 0xf5, 0x88, 0x89, 0xee);
struct DECLSPEC_UUID("e57aa735-dcdb-4c72-9c61-0591f58889ee") IDCompositionSkewTransform : public IDCompositionTransform
{
    DCOMP_PROPERTY(AngleX);
    DCOMP_PROPERTY(AngleY);
    DCOMP_PROPERTY(CenterX);
    DCOMP_PROPERTY(CenterY);
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionSkewTransform, 0xe57aa735, 0xdcdb, 0x4c72, 0x9c, 0x61, 0x05, 0x91, 0xf5, 0x88, 0x89, 0xee)
#endif

DEFINE_GUID(IID_IDCompositionMatrixTransform, 0x16cdff07, 0xc503, 0x419c, 0x83, 0xf2, 0x09, 0x65, 0xc7, 0xaf, 0x1f, 0xa6);
struct DECLSPEC_UUID("16cdff07-c503-419c-83f2-0965c7af1fa6") IDCompositionMatrixTransform : public IDCompositionTransform
{
    STDMETHOD(SetMatrix)(const D2D_MATRIX_3X2_F &) PURE;
#ifdef _MSC_VER
    STDMETHOD(SetMatrixElement)(int, int, float) PURE;
    STDMETHOD(SetMatrixElement)(int, int, IDCompositionAnimation *) PURE;
#else
    STDMETHOD(SetMatrixElement)(int, int, IDCompositionAnimation *) PURE;
    STDMETHOD(SetMatrixElement)(int, int, float) PURE;
#endif
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionMatrixTransform, 0x16cdff07, 0xc503, 0x419c, 0x83, 0xf2, 0x09, 0x65, 0xc7, 0xaf, 0x1f, 0xa6)
#endif

DEFINE_GUID(IID_IDCompositionEffectGroup, 0xa7929a74, 0xe6b2, 0x4bd6, 0x8b, 0x95, 0x40, 0x40, 0x11, 0x9c, 0xa3, 0x4d);
struct DECLSPEC_UUID("a7929a74-e6b2-4bd6-8b95-4040119ca34d") IDCompositionEffectGroup : public IDCompositionEffect
{
    DCOMP_PROPERTY(Opacity);
    STDMETHOD(SetTransform3D)(IDCompositionTransform3D *) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionEffectGroup, 0xa7929a74, 0xe6b2, 0x4bd6, 0x8b, 0x95, 0x40, 0x40, 0x11, 0x9c, 0xa3, 0x4d)
#endif

DEFINE_GUID(IID_IDCompositionClip, 0x64ac3703, 0x9d3f, 0x45ec, 0xa1, 0x09, 0x7c, 0xac, 0x0e, 0x7a, 0x13, 0xa7);
struct DECLSPEC_UUID("64ac3703-9d3f-45ec-a109-7cac0e7a13a7") IDCompositionClip : public IUnknown
{
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionClip, 0x64ac3703, 0x9d3f, 0x45ec, 0xa1, 0x09, 0x7c, 0xac, 0x0e, 0x7a, 0x13, 0xa7)
#endif

DEFINE_GUID(IID_IDCompositionRectangleClip, 0x9842ad7d, 0xd9cf, 0x4908, 0xae, 0xd7, 0x48, 0xb5, 0x1d, 0xa5, 0xe7, 0xc2);
struct DECLSPEC_UUID("9842ad7d-d9cf-4908-aed7-48b51da5e7c2") IDCompositionRectangleClip : public IDCompositionClip
{
    DCOMP_PROPERTY(Left);
    DCOMP_PROPERTY(Top);
    DCOMP_PROPERTY(Right);
    DCOMP_PROPERTY(Bottom);
    DCOMP_PROPERTY(TopLeftRadiusX);
    DCOMP_PROPERTY(TopLeftRadiusY);
    DCOMP_PROPERTY(TopRightRadiusX);
    DCOMP_PROPERTY(TopRightRadiusY);
    DCOMP_PROPERTY(BottomLeftRadiusX);
    DCOMP_PROPERTY(BottomLeftRadiusY);
    DCOMP_PROPERTY(BottomRightRadiusX);
    DCOMP_PROPERTY(BottomRightRadiusY);
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionRectangleClip, 0x9842ad7d, 0xd9cf, 0x4908, 0xae, 0xd7, 0x48, 0xb5, 0x1d, 0xa5, 0xe7, 0xc2)
#endif

DEFINE_GUID(IID_IDCompositionVisual, 0x4d93059d, 0x097b, 0x4651, 0x9a, 0x60, 0xf0, 0xf2, 0x51, 0x16, 0xe2, 0xf3);
struct DECLSPEC_UUID("4d93059d-097b-4651-9a60-f0f25116e2f3") IDCompositionVisual : public IUnknown
{
    DCOMP_PROPERTY(OffsetX);
    DCOMP_PROPERTY(OffsetY);
    DCOMP_OVERLOAD(SetTransform, const D2D_MATRIX_3X2_F &, IDCompositionTransform *);
    STDMETHOD(SetTransformParent)(IDCompositionVisual *) PURE;
    STDMETHOD(SetEffect)(IDCompositionEffect *) PURE;
    STDMETHOD(SetBitmapInterpolationMode)(DCOMPOSITION_BITMAP_INTERPOLATION_MODE) PURE;
    STDMETHOD(SetBorderMode)(DCOMPOSITION_BORDER_MODE) PURE;
    DCOMP_OVERLOAD(SetClip, const D2D_RECT_F &, IDCompositionClip *);
    STDMETHOD(SetContent)(IUnknown *) PURE;
    STDMETHOD(AddVisual)(IDCompositionVisual *, BOOL, IDCompositionVisual *) PURE;
    STDMETHOD(RemoveVisual)(IDCompositionVisual *) PURE;
    STDMETHOD(RemoveAllVisuals)() PURE;
    STDMETHOD(SetCompositeMode)(DCOMPOSITION_COMPOSITE_MODE) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionVisual, 0x4d93059d, 0x097b, 0x4651, 0x9a, 0x60, 0xf0, 0xf2, 0x51, 0x16, 0xe2, 0xf3)
#endif

DEFINE_GUID(IID_IDCompositionVisual2, 0xe8de1639, 0x4331, 0x4b26, 0xbc, 0x5f, 0x6a, 0x32, 0x1d, 0x34, 0x7a, 0x85);
struct DECLSPEC_UUID("e8de1639-4331-4b26-bc5f-6a321d347a85") IDCompositionVisual2 : public IDCompositionVisual
{
    STDMETHOD(SetOpacityMode)(DCOMPOSITION_OPACITY_MODE) PURE;
    STDMETHOD(SetBackFaceVisibility)(DCOMPOSITION_BACKFACE_VISIBILITY) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionVisual2, 0xe8de1639, 0x4331, 0x4b26, 0xbc, 0x5f, 0x6a, 0x32, 0x1d, 0x34, 0x7a, 0x85)
#endif

DEFINE_GUID(IID_IDCompositionTarget, 0xeacdd04c, 0x117e, 0x4e17, 0x88, 0xf4, 0xd1, 0xb1, 0x2b, 0x0e, 0x3d, 0x89);
struct DECLSPEC_UUID("eacdd04c-117e-4e17-88f4-d1b12b0e3d89") IDCompositionTarget : public IUnknown
{
    STDMETHOD(SetRoot)(IDCompositionVisual *) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionTarget, 0xeacdd04c, 0x117e, 0x4e17, 0x88, 0xf4, 0xd1, 0xb1, 0x2b, 0x0e, 0x3d, 0x89)
#endif

DEFINE_GUID(IID_IDCompositionSurfaceFactory, 0xe334bc12, 0x3937, 0x4e02, 0x85, 0xeb, 0xfc, 0xf4, 0xeb, 0x30, 0xd2, 0xc8);
struct DECLSPEC_UUID("e334bc12-3937-4e02-85eb-fcf4eb30d2c8") IDCompositionSurfaceFactory : public IUnknown
{
    STDMETHOD(CreateSurface)(UINT, UINT, DXGI_FORMAT, DXGI_ALPHA_MODE, IDCompositionSurface **) PURE;
    STDMETHOD(CreateVirtualSurface)(UINT, UINT, DXGI_FORMAT, DXGI_ALPHA_MODE, IDCompositionVirtualSurface **) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionSurfaceFactory, 0xe334bc12, 0x3937, 0x4e02, 0x85, 0xeb, 0xfc, 0xf4, 0xeb, 0x30, 0xd2, 0xc8)
#endif

DEFINE_GUID(IID_IDCompositionDevice, 0xc37ea93a, 0xe7aa, 0x450d, 0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3);
struct DECLSPEC_UUID("c37ea93a-e7aa-450d-b16f-9746cb0407f3") IDCompositionDevice : public IUnknown
{
    STDMETHOD(Commit)() PURE;
    STDMETHOD(WaitForCommitCompletion)() PURE;
    STDMETHOD(GetFrameStatistics)(DCOMPOSITION_FRAME_STATISTICS *) PURE;
    STDMETHOD(CreateTargetForHwnd)(HWND, BOOL, IDCompositionTarget **) PURE;
    STDMETHOD(CreateVisual)(IDCompositionVisual **) PURE;
    STDMETHOD(CreateSurface)(UINT, UINT, DXGI_FORMAT, DXGI_ALPHA_MODE, IDCompositionSurface **) PURE;
    STDMETHOD(CreateVirtualSurface)(UINT, UINT, DXGI_FORMAT, DXGI_ALPHA_MODE, IDCompositionVirtualSurface **) PURE;
    STDMETHOD(CreateSurfaceFromHandle)(HANDLE, IUnknown **) PURE;
    STDMETHOD(CreateSurfaceFromHwnd)(HWND, IUnknown **) PURE;
    STDMETHOD(CreateTranslateTransform)(IDCompositionTranslateTransform **) PURE;
    STDMETHOD(CreateScaleTransform)(IDCompositionScaleTransform **) PURE;
    STDMETHOD(CreateRotateTransform)(IDCompositionRotateTransform **) PURE;
    STDMETHOD(CreateSkewTransform)(IDCompositionSkewTransform **) PURE;
    STDMETHOD(CreateMatrixTransform)(IDCompositionMatrixTransform **) PURE;
    STDMETHOD(CreateTransformGroup)(IDCompositionTransform **, UINT, IDCompositionTransform **) PURE;
    STDMETHOD(CreateTranslateTransform3D)(IDCompositionTranslateTransform3D **) PURE;
    STDMETHOD(CreateScaleTransform3D)(IDCompositionScaleTransform3D **) PURE;
    STDMETHOD(CreateRotateTransform3D)(IDCompositionRotateTransform3D **) PURE;
    STDMETHOD(CreateMatrixTransform3D)(IDCompositionMatrixTransform3D **) PURE;
    STDMETHOD(CreateTransform3DGroup)(IDCompositionTransform3D **, UINT, IDCompositionTransform3D **) PURE;
    STDMETHOD(CreateEffectGroup)(IDCompositionEffectGroup **) PURE;
    STDMETHOD(CreateRectangleClip)(IDCompositionRectangleClip **) PURE;
    STDMETHOD(CreateAnimation)(IDCompositionAnimation **) PURE;
    STDMETHOD(CheckDeviceState)(BOOL *) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionDevice, 0xc37ea93a, 0xe7aa, 0x450d, 0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3)
#endif

DEFINE_GUID(IID_IDCompositionDevice2, 0x75f6468d, 0x1b8e, 0x447c, 0x9b, 0xc6, 0x75, 0xfe, 0xa8, 0x0b, 0x5b, 0x25);
struct DECLSPEC_UUID("75f6468d-1b8e-447c-9bc6-75fea80b5b25") IDCompositionDevice2 : public IUnknown
{
    STDMETHOD(Commit)() PURE;
    STDMETHOD(WaitForCommitCompletion)() PURE;
    STDMETHOD(GetFrameStatistics)(DCOMPOSITION_FRAME_STATISTICS *) PURE;
    STDMETHOD(CreateVisual)(IDCompositionVisual2 **) PURE;
    STDMETHOD(CreateSurfaceFactory)(IUnknown *, IDCompositionSurfaceFactory **) PURE;
    STDMETHOD(CreateSurface)(UINT, UINT, DXGI_FORMAT, DXGI_ALPHA_MODE, IDCompositionSurface **) PURE;
    STDMETHOD(CreateVirtualSurface)(UINT, UINT, DXGI_FORMAT, DXGI_ALPHA_MODE, IDCompositionVirtualSurface **) PURE;
    STDMETHOD(CreateTranslateTransform)(IDCompositionTranslateTransform **) PURE;
    STDMETHOD(CreateScaleTransform)(IDCompositionScaleTransform **) PURE;
    STDMETHOD(CreateRotateTransform)(IDCompositionRotateTransform **) PURE;
    STDMETHOD(CreateSkewTransform)(IDCompositionSkewTransform **) PURE;
    STDMETHOD(CreateMatrixTransform)(IDCompositionMatrixTransform **) PURE;
    STDMETHOD(CreateTransformGroup)(IDCompositionTransform **, UINT, IDCompositionTransform **) PURE;
    STDMETHOD(CreateTranslateTransform3D)(IDCompositionTranslateTransform3D **) PURE;
    STDMETHOD(CreateScaleTransform3D)(IDCompositionScaleTransform3D **) PURE;
    STDMETHOD(CreateRotateTransform3D)(IDCompositionRotateTransform3D **) PURE;
    STDMETHOD(CreateMatrixTransform3D)(IDCompositionMatrixTransform3D **) PURE;
    STDMETHOD(CreateTransform3DGroup)(IDCompositionTransform3D **, UINT, IDCompositionTransform3D **) PURE;
    STDMETHOD(CreateEffectGroup)(IDCompositionEffectGroup **) PURE;
    STDMETHOD(CreateRectangleClip)(IDCompositionRectangleClip **) PURE;
    STDMETHOD(CreateAnimation)(IDCompositionAnimation **) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionDevice2, 0x75f6468d, 0x1b8e, 0x447c, 0x9b, 0xc6, 0x75, 0xfe, 0xa8, 0x0b, 0x5b, 0x25)
#endif

DEFINE_GUID(IID_IDCompositionDesktopDevice, 0x5f4633fe, 0x1e08, 0x4cb8, 0x8c, 0x75, 0xce, 0x24, 0x33, 0x3f, 0x56, 0x02);
struct DECLSPEC_UUID("5f4633fe-1e08-4cb8-8c75-ce24333f5602") IDCompositionDesktopDevice : public IDCompositionDevice2
{
    STDMETHOD(CreateTargetForHwnd)(HWND, BOOL, IDCompositionTarget **) PURE;
    STDMETHOD(CreateSurfaceFromHandle)(HANDLE, IUnknown **) PURE;
    STDMETHOD(CreateSurfaceFromHwnd)(HWND, IUnknown **) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionDesktopDevice, 0x5f4633fe, 0x1e08, 0x4cb8, 0x8c, 0x75, 0xce, 0x24, 0x33, 0x3f, 0x56, 0x02)
#endif

DEFINE_GUID(IID_IDCompositionDevice3, 0x0987cb06, 0xf916, 0x48bf, 0x8d, 0x35, 0xce, 0x76, 0x41, 0x78, 0x1b, 0xd9);
struct DECLSPEC_UUID("0987cb06-f916-48bf-8d35-ce7641781bd9") IDCompositionDevice3 : public IDCompositionDevice2
{
    STDMETHOD(CreateGaussianBlurEffect)(IDCompositionGaussianBlurEffect **) PURE;
    STDMETHOD(CreateBrightnessEffect)(IDCompositionBrightnessEffect **) PURE;
    STDMETHOD(CreateColorMatrixEffect)(IDCompositionColorMatrixEffect **) PURE;
    STDMETHOD(CreateShadowEffect)(IDCompositionShadowEffect **) PURE;
    STDMETHOD(CreateHueRotationEffect)(IDCompositionHueRotationEffect **) PURE;
    STDMETHOD(CreateSaturationEffect)(IDCompositionSaturationEffect **) PURE;
    STDMETHOD(CreateTurbulenceEffect)(IDCompositionTurbulenceEffect **) PURE;
    STDMETHOD(CreateLinearTransferEffect)(IDCompositionLinearTransferEffect **) PURE;
    STDMETHOD(CreateTableTransferEffect)(IDCompositionTableTransferEffect **) PURE;
    STDMETHOD(CreateCompositeEffect)(IDCompositionCompositeEffect **) PURE;
    STDMETHOD(CreateBlendEffect)(IDCompositionBlendEffect **) PURE;
    STDMETHOD(CreateArithmeticCompositeEffect)(IDCompositionArithmeticCompositeEffect **) PURE;
    STDMETHOD(CreateAffineTransform2DEffect)(IDCompositionAffineTransform2DEffect **) PURE;
};
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionDevice3, 0x0987cb06, 0xf916, 0x48bf, 0x8d, 0x35, 0xce, 0x76, 0x41, 0x78, 0x1b, 0xd9)
#endif

#undef DCOMP_PROPERTY
#undef DCOMP_OVERLOAD
#endif

STDAPI DCompositionCreateDevice(IDXGIDevice *, REFIID, void **);
STDAPI DCompositionCreateDevice2(IUnknown *, REFIID, void **);
STDAPI DCompositionCreateDevice3(IUnknown *, REFIID, void **);
