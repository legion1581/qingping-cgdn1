/* Paravirtual BT controller for stock CGDN1 4.8.5 (see README.md). Xtensa, windowed ABI. */
    .equ PVBASE,      0x3ff7e000
    .equ PV_TX_ADDR,  0x00
    .equ PV_TX_LEN,   0x04
    .equ PV_RX_LEN,   0x08
    .equ PV_RX_ACK,   0x0c
    .equ PV_CB,       0x14
    .equ PV_STATE,    0x18
    .equ PV_RXWIN,    0x100
    .equ XTASKCREATE, 0x40095500
    .equ VTASKDELAY,  0x400960f8
    .equ TASKNAME,    0x3f43f1fd

/* ---- trampolines at the stock entry points ---------------------------------------- */

    .section .t_check, "ax"            /* bool esp_vhci_host_check_send_available(void) */
    entry   a1, 32
    movi.n  a2, 1
    retw.n

    .section .t_send, "ax"             /* void esp_vhci_host_send_packet(uint8_t*, uint16_t) */
    entry   a1, 32
    mov.n   a10, a2
    mov.n   a11, a3
    call8   pv_send
    retw.n

    .section .t_reg, "ax"              /* esp_err_t esp_vhci_host_register_callback(cb*) */
    entry   a1, 32
    mov.n   a10, a2
    call8   pv_register
    mov.n   a2, a10
    retw.n

    .section .t_init, "ax"             /* esp_err_t esp_bt_controller_init(cfg*) */
    entry   a1, 32
    call8   pv_init
    mov.n   a2, a10
    retw.n

    .section .t_enable, "ax"           /* esp_err_t esp_bt_controller_enable(mode) */
    entry   a1, 32
    call8   pv_enable
    mov.n   a2, a10
    retw.n

    .section .t_status, "ax"           /* esp_bt_controller_status_t get_status(void) */
    entry   a1, 32
    call8   pv_status
    mov.n   a2, a10
    retw.n

/* ---- the shim (in the old esp_bt_controller_init body) ----------------------------- */

    .section .blob, "ax"
    .literal_position
    .literal .Lpvbase, PVBASE
    .literal .Lcreate, XTASKCREATE
    .literal .Ldelay, VTASKDELAY
    .literal .Lname, TASKNAME
    .literal .Lnoaff, 0x7fffffff
    .literal .Lrxtask, pv_rx_task

    .align 4
pv_init:                                /* status INITED, start the RX task */
    entry   a1, 48
    l32r    a8, .Lpvbase
    movi.n  a9, 1
    s32i    a9, a8, PV_STATE
    l32r    a10, .Lrxtask
    l32r    a11, .Lname
    movi    a12, 3072
    movi.n  a13, 0
    movi    a14, 22
    movi.n  a15, 0
    l32r    a8, .Lnoaff
    s32i    a8, a1, 0                   /* 7th argument: xCoreID = tskNO_AFFINITY */
    l32r    a8, .Lcreate
    callx8  a8
    movi.n  a2, 0
    retw.n

    .align 4
pv_enable:
    entry   a1, 32
    l32r    a8, .Lpvbase
    movi.n  a9, 2                       /* ESP_BT_CONTROLLER_STATUS_ENABLED */
    s32i    a9, a8, PV_STATE
    movi.n  a2, 0
    retw.n

    .align 4
pv_status:
    entry   a1, 32
    l32r    a8, .Lpvbase
    l32i    a2, a8, PV_STATE
    retw.n

    .align 4
pv_register:
    entry   a1, 32
    l32r    a8, .Lpvbase
    s32i    a2, a8, PV_CB
    movi.n  a2, 0
    retw.n

    .align 4
pv_send:
    entry   a1, 32
    l32r    a8, .Lpvbase
    s32i    a2, a8, PV_TX_ADDR
    extui   a3, a3, 0, 16
    s32i    a3, a8, PV_TX_LEN           /* sends the packet */
    retw.n

    .align 4
pv_rx_task:                             /* hand received packets to the host stack */
    entry   a1, 32
.Lloop:
    l32r    a8, .Lpvbase
    l32i    a3, a8, PV_RX_LEN
    beqz    a3, .Lidle
    l32i    a4, a8, PV_CB               /* esp_vhci_host_callback_t* */
    beqz    a4, .Lack
    l32i    a9, a4, 4                   /* ->notify_host_recv(data, len) */
    beqz    a9, .Lack
    addmi   a10, a8, PV_RXWIN
    mov.n   a11, a3
    callx8  a9
.Lack:
    l32r    a8, .Lpvbase
    movi.n  a9, 1
    s32i    a9, a8, PV_RX_ACK
    j       .Lloop
.Lidle:
    movi.n  a10, 1
    l32r    a8, .Ldelay
    callx8  a8
    j       .Lloop
