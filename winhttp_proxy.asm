; DQM4FlatWorld - winhttp.dll x64 forwarding thunks
; Preserves all registers and stack frames for zero-overhead forwarding to System32\winhttp.dll

EXTERN g_OrigProcs:QWORD

.code

PROXY_FN MACRO name, idx
PUBLIC proxy_&name
proxy_&name PROC
    jmp qword ptr [g_OrigProcs + (idx * 8)]
proxy_&name ENDP
ENDM

PROXY_FN DllCanUnloadNow, 0
PROXY_FN DllGetClassObject, 1
PROXY_FN Private1, 2
PROXY_FN SvchostPushServiceGlobals, 3
PROXY_FN WinHttpAddRequestHeaders, 4
PROXY_FN WinHttpAddRequestHeadersEx, 5
PROXY_FN WinHttpAutoProxySvcMain, 6
PROXY_FN WinHttpCheckPlatform, 7
PROXY_FN WinHttpCloseHandle, 8
PROXY_FN WinHttpConnect, 9
PROXY_FN WinHttpConnectionDeletePolicyEntries, 10
PROXY_FN WinHttpConnectionDeletePolicyEntriesByAppSid, 11
PROXY_FN WinHttpConnectionDeleteProxyInfo, 12
PROXY_FN WinHttpConnectionFreeNameList, 13
PROXY_FN WinHttpConnectionFreeProxyInfo, 14
PROXY_FN WinHttpConnectionFreeProxyList, 15
PROXY_FN WinHttpConnectionGetNameList, 16
PROXY_FN WinHttpConnectionGetProxyInfo, 17
PROXY_FN WinHttpConnectionGetProxyList, 18
PROXY_FN WinHttpConnectionOnlyConvert, 19
PROXY_FN WinHttpConnectionOnlyReceive, 20
PROXY_FN WinHttpConnectionOnlySend, 21
PROXY_FN WinHttpConnectionSetPolicyEntries, 22
PROXY_FN WinHttpConnectionSetProxyInfo, 23
PROXY_FN WinHttpConnectionUpdateIfIndexTable, 24
PROXY_FN WinHttpCrackUrl, 25
PROXY_FN WinHttpCreateProxyList, 26
PROXY_FN WinHttpCreateProxyManager, 27
PROXY_FN WinHttpCreateProxyResolver, 28
PROXY_FN WinHttpCreateProxyResult, 29
PROXY_FN WinHttpCreateUiCompatibleProxyString, 30
PROXY_FN WinHttpCreateUrl, 31
PROXY_FN WinHttpDetectAutoProxyConfigUrl, 32
PROXY_FN WinHttpFreeProxyResult, 33
PROXY_FN WinHttpFreeProxyResultEx, 34
PROXY_FN WinHttpFreeProxySettings, 35
PROXY_FN WinHttpFreeProxySettingsEx, 36
PROXY_FN WinHttpFreeQueryConnectionGroupResult, 37
PROXY_FN WinHttpGetDefaultProxyConfiguration, 38
PROXY_FN WinHttpGetIEProxyConfigForCurrentUser, 39
PROXY_FN WinHttpGetProxyForUrl, 40
PROXY_FN WinHttpGetProxyForUrlEx, 41
PROXY_FN WinHttpGetProxyForUrlEx2, 42
PROXY_FN WinHttpGetProxyForUrlHvsi, 43
PROXY_FN WinHttpGetProxyResult, 44
PROXY_FN WinHttpGetProxyResultEx, 45
PROXY_FN WinHttpGetProxySettingsEx, 46
PROXY_FN WinHttpGetProxySettingsResultEx, 47
PROXY_FN WinHttpGetProxySettingsVersion, 48
PROXY_FN WinHttpGetTunnelSocket, 49
PROXY_FN WinHttpOpen, 50
PROXY_FN WinHttpOpenRequest, 51
PROXY_FN WinHttpPacJsWorkerMain, 52
PROXY_FN WinHttpProbeConnectivity, 53
PROXY_FN WinHttpProtocolCompleteUpgrade, 54
PROXY_FN WinHttpProtocolReceive, 55
PROXY_FN WinHttpProtocolSend, 56
PROXY_FN WinHttpQueryAuthSchemes, 57
PROXY_FN WinHttpQueryConnectionGroup, 58
PROXY_FN WinHttpQueryDataAvailable, 59
PROXY_FN WinHttpQueryHeaders, 60
PROXY_FN WinHttpQueryHeadersEx, 61
PROXY_FN WinHttpQueryOption, 62
PROXY_FN WinHttpReadData, 63
PROXY_FN WinHttpReadDataEx, 64
PROXY_FN WinHttpReadProxySettings, 65
PROXY_FN WinHttpReadProxySettingsHvsi, 66
PROXY_FN WinHttpReceiveResponse, 67
PROXY_FN WinHttpRefreshProxySettings, 68
PROXY_FN WinHttpRegisterProxyChangeNotification, 69
PROXY_FN WinHttpResetAutoProxy, 70
PROXY_FN WinHttpResolverGetProxyForUrl, 71
PROXY_FN WinHttpSaveProxyCredentials, 72
PROXY_FN WinHttpSendRequest, 73
PROXY_FN WinHttpSetCredentials, 74
PROXY_FN WinHttpSetDefaultProxyConfiguration, 75
PROXY_FN WinHttpSetOption, 76
PROXY_FN WinHttpSetProxySettingsPerUser, 77
PROXY_FN WinHttpSetSecureLegacyServersAppCompat, 78
PROXY_FN WinHttpSetStatusCallback, 79
PROXY_FN WinHttpSetTimeouts, 80
PROXY_FN WinHttpTimeFromSystemTime, 81
PROXY_FN WinHttpTimeToSystemTime, 82
PROXY_FN WinHttpUnregisterProxyChangeNotification, 83
PROXY_FN WinHttpWebSocketClose, 84
PROXY_FN WinHttpWebSocketCompleteUpgrade, 85
PROXY_FN WinHttpWebSocketQueryCloseStatus, 86
PROXY_FN WinHttpWebSocketReceive, 87
PROXY_FN WinHttpWebSocketSend, 88
PROXY_FN WinHttpWebSocketShutdown, 89
PROXY_FN WinHttpWriteData, 90
PROXY_FN WinHttpWriteProxySettings, 91

; =============================================================================
; Surgical Distance-Aware Downward-Only (-Z) Occlusion Bounds Hooks (v4.2.0)
; Replaces global r.ExpandAllOcclusionTestedBBoxesAmount=2000 with exact -Z
; expansion only beyond PlaneDistance (0 cm bloat on nearby bamboo & 0 cm +Z/XY)
; =============================================================================
EXTERN g_OccHookActive:BYTE
EXTERN g_ExpandOccFloatPtr:QWORD
EXTERN g_HwOccResume:QWORD
EXTERN g_HzbOccResume:QWORD
EXTERN AdjustOcclusionBounds:PROC

PUBLIC OccHookHW
OccHookHW PROC
    cmp     byte ptr [g_OccHookActive], 0
    je      hw_done

    push    rbp
    mov     rbp, rsp
    and     rsp, -16
    sub     rsp, 0B0h

    mov     qword ptr [rsp+20h], rax
    mov     qword ptr [rsp+28h], rdx
    mov     qword ptr [rsp+30h], r8
    mov     qword ptr [rsp+38h], r9
    mov     qword ptr [rsp+40h], r10
    mov     qword ptr [rsp+48h], r11
    movaps  xmmword ptr [rsp+50h], xmm0
    movaps  xmmword ptr [rsp+60h], xmm1
    movaps  xmmword ptr [rsp+70h], xmm2
    movaps  xmmword ptr [rsp+80h], xmm3
    movaps  xmmword ptr [rsp+90h], xmm4
    movaps  xmmword ptr [rsp+0A0h], xmm5

    lea     rdx, [rsi + 50h]
    call    AdjustOcclusionBounds
    mov     rcx, rax

    movaps  xmm5, xmmword ptr [rsp+0A0h]
    movaps  xmm4, xmmword ptr [rsp+90h]
    movaps  xmm3, xmmword ptr [rsp+80h]
    movaps  xmm2, xmmword ptr [rsp+70h]
    movaps  xmm1, xmmword ptr [rsp+60h]
    movaps  xmm0, xmmword ptr [rsp+50h]
    mov     r11, qword ptr [rsp+48h]
    mov     r10, qword ptr [rsp+40h]
    mov     r9,  qword ptr [rsp+38h]
    mov     r8,  qword ptr [rsp+30h]
    mov     rdx, qword ptr [rsp+28h]
    mov     rax, qword ptr [rsp+20h]

    mov     rsp, rbp
    pop     rbp

hw_done:
    movups  xmm9, xmmword ptr [rcx]
    push    rax
    mov     rax, qword ptr [g_ExpandOccFloatPtr]
    movss   xmm12, dword ptr [rax]
    pop     rax
    cvtps2pd xmm12, xmm12
    jmp     qword ptr [g_HwOccResume]
OccHookHW ENDP

PUBLIC OccHookHZB
OccHookHZB PROC
    cmp     byte ptr [g_OccHookActive], 0
    je      hzb_done

    push    rbp
    mov     rbp, rsp
    and     rsp, -16
    sub     rsp, 0B0h

    mov     qword ptr [rsp+20h], rax
    mov     qword ptr [rsp+28h], rdx
    mov     qword ptr [rsp+30h], r8
    mov     qword ptr [rsp+38h], r9
    mov     qword ptr [rsp+40h], r10
    mov     qword ptr [rsp+48h], r11
    movaps  xmmword ptr [rsp+50h], xmm0
    movaps  xmmword ptr [rsp+60h], xmm1
    movaps  xmmword ptr [rsp+70h], xmm2
    movaps  xmmword ptr [rsp+80h], xmm3
    movaps  xmmword ptr [rsp+90h], xmm4
    movaps  xmmword ptr [rsp+0A0h], xmm5

    lea     rdx, [r14 + 50h]
    call    AdjustOcclusionBounds
    mov     rcx, rax

    movaps  xmm5, xmmword ptr [rsp+0A0h]
    movaps  xmm4, xmmword ptr [rsp+90h]
    movaps  xmm3, xmmword ptr [rsp+80h]
    movaps  xmm2, xmmword ptr [rsp+70h]
    movaps  xmm1, xmmword ptr [rsp+60h]
    movaps  xmm0, xmmword ptr [rsp+50h]
    mov     r11, qword ptr [rsp+48h]
    mov     r10, qword ptr [rsp+40h]
    mov     r9,  qword ptr [rsp+38h]
    mov     r8,  qword ptr [rsp+30h]
    mov     rdx, qword ptr [rsp+28h]
    mov     rax, qword ptr [rsp+20h]

    mov     rsp, rbp
    pop     rbp

hzb_done:
    movups  xmm10, xmmword ptr [rcx]
    push    rax
    mov     rax, qword ptr [g_ExpandOccFloatPtr]
    movss   xmm11, dword ptr [rax]
    pop     rax
    cvtps2pd xmm11, xmm11
    jmp     qword ptr [g_HzbOccResume]
OccHookHZB ENDP

END
