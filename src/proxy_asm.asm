; Zero-overhead x64 tail-call trampolines for forwarding system dxgi.dll exports
.data
EXTERN g_orig_ApplyCompatResolutionQuirking:QWORD
EXTERN g_orig_CompatString:QWORD
EXTERN g_orig_CompatValue:QWORD
EXTERN g_orig_DXGID3D10CreateDevice:QWORD
EXTERN g_orig_DXGID3D10CreateLayeredDevice:QWORD
EXTERN g_orig_DXGID3D10GetLayeredDeviceSize:QWORD
EXTERN g_orig_DXGID3D10RegisterLayers:QWORD
EXTERN g_orig_DXGIDeclareAdapterRemovalSupport:QWORD
EXTERN g_orig_DXGIDisableVBlankVirtualization:QWORD
EXTERN g_orig_DXGIDumpJournal:QWORD
EXTERN g_orig_DXGIGetDebugInterface1:QWORD
EXTERN g_orig_DXGIReportAdapterConfiguration:QWORD
EXTERN g_orig_PIXBeginCapture:QWORD
EXTERN g_orig_PIXEndCapture:QWORD
EXTERN g_orig_PIXGetCaptureState:QWORD
EXTERN g_orig_SetAppCompatStringPointer:QWORD
EXTERN g_orig_UpdateHMDEmulationStatus:QWORD

.code
fwd_ApplyCompatResolutionQuirking PROC
    jmp qword ptr [g_orig_ApplyCompatResolutionQuirking]
fwd_ApplyCompatResolutionQuirking ENDP

fwd_CompatString PROC
    jmp qword ptr [g_orig_CompatString]
fwd_CompatString ENDP

fwd_CompatValue PROC
    jmp qword ptr [g_orig_CompatValue]
fwd_CompatValue ENDP

fwd_DXGID3D10CreateDevice PROC
    jmp qword ptr [g_orig_DXGID3D10CreateDevice]
fwd_DXGID3D10CreateDevice ENDP

fwd_DXGID3D10CreateLayeredDevice PROC
    jmp qword ptr [g_orig_DXGID3D10CreateLayeredDevice]
fwd_DXGID3D10CreateLayeredDevice ENDP

fwd_DXGID3D10GetLayeredDeviceSize PROC
    jmp qword ptr [g_orig_DXGID3D10GetLayeredDeviceSize]
fwd_DXGID3D10GetLayeredDeviceSize ENDP

fwd_DXGID3D10RegisterLayers PROC
    jmp qword ptr [g_orig_DXGID3D10RegisterLayers]
fwd_DXGID3D10RegisterLayers ENDP

fwd_DXGIDeclareAdapterRemovalSupport PROC
    jmp qword ptr [g_orig_DXGIDeclareAdapterRemovalSupport]
fwd_DXGIDeclareAdapterRemovalSupport ENDP

fwd_DXGIDisableVBlankVirtualization PROC
    jmp qword ptr [g_orig_DXGIDisableVBlankVirtualization]
fwd_DXGIDisableVBlankVirtualization ENDP

fwd_DXGIDumpJournal PROC
    jmp qword ptr [g_orig_DXGIDumpJournal]
fwd_DXGIDumpJournal ENDP

fwd_DXGIGetDebugInterface1 PROC
    jmp qword ptr [g_orig_DXGIGetDebugInterface1]
fwd_DXGIGetDebugInterface1 ENDP

fwd_DXGIReportAdapterConfiguration PROC
    jmp qword ptr [g_orig_DXGIReportAdapterConfiguration]
fwd_DXGIReportAdapterConfiguration ENDP

fwd_PIXBeginCapture PROC
    jmp qword ptr [g_orig_PIXBeginCapture]
fwd_PIXBeginCapture ENDP

fwd_PIXEndCapture PROC
    jmp qword ptr [g_orig_PIXEndCapture]
fwd_PIXEndCapture ENDP

fwd_PIXGetCaptureState PROC
    jmp qword ptr [g_orig_PIXGetCaptureState]
fwd_PIXGetCaptureState ENDP

fwd_SetAppCompatStringPointer PROC
    jmp qword ptr [g_orig_SetAppCompatStringPointer]
fwd_SetAppCompatStringPointer ENDP

fwd_UpdateHMDEmulationStatus PROC
    jmp qword ptr [g_orig_UpdateHMDEmulationStatus]
fwd_UpdateHMDEmulationStatus ENDP

END
