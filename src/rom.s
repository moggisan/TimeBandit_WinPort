| Minimal replacement "TOS ROM" for running Time Bandit on a Musashi core.
| OS calls are handled in C: the opcode 0xF0nn is intercepted by the host's
| instruction hook (HLE n). Each HLE is preceded by a nop so the host can
| "retry" a blocking call by jumping back to the nop.

	.macro HLE n
	.word 0xF000 + \n
	.endm

	.text
	.globl rom_start
rom_start:
| ---- OS header (pointed to by _sysbase) ----
os_header:
	bra.s   1f
	.word   0x0102              | os_version (TOS 1.02)
	.long   rom_reset           | reseth
	.long   os_header           | os_beg
	.long   0x00008000          | os_end
	.long   0                   | os_rsvl
	.long   0                   | os_magic
	.long   0x11201985          | os_date
	.word   0x0003              | os_conf (USA, PAL)
	.word   0x1985              | os_dosdate
1:
rom_reset:
	nop
	HLE     0xFF
	bra.s   rom_reset

| ---- GEMDOS ----
	.globl  trap1
trap1:
	nop
	HLE     1
	rte

| ---- AES / VDI (unsupported: return) ----
	.globl  trap2
trap2:
	rte

| ---- BIOS ----
	.globl  trap13
trap13:
	nop
	HLE     13
	rte

| ---- XBIOS ----
	.globl  trap14
trap14:
	nop
	HLE     14
	rte

	.globl  sup_call
sup_call:                       | Supexec: a0 = function
	jsr     (a0)
	rte

	.globl  vsync_wait
vsync_wait:
	move.l  0x466,d0
1:	cmp.l   0x466,d0
	beq.s   1b
	rte

| ---- Line-A ----
	.globl  linea
linea:
	nop
	HLE     10
	rte

| ---- default no-op handlers ----
	.globl  rte_only
rte_only:
	rte
	.globl  rts_only
rts_only:
	rts

| ---- VBL (level 4 autovector, 0x70) ----
	.globl  vbl
vbl:
	addq.l  #1,0x466            | _frclock
	subq.w  #1,0x452            | vblsem
	bmi     vbl_out
	movem.l d0-d7/a0-a6,-(sp)
	addq.l  #1,0x462            | _vbclock
	move.l  0x45a,d0            | colorptr
	beq.s   1f
	move.l  d0,a0
	lea     0xffff8240,a1
	moveq   #15,d1
2:	move.w  (a0)+,(a1)+
	dbra    d1,2b
	clr.l   0x45a
1:	move.l  0x45e,d0            | screenpt
	beq.s   3f
	move.l  d0,0x44e
	lsr.l   #8,d0
	move.b  d0,0xffff8203
	lsr.w   #8,d0
	move.b  d0,0xffff8201
	clr.l   0x45e
3:	move.w  0x454,d7            | nvbls
	beq.s   5f
	subq.w  #1,d7
	move.l  0x456,a0            | _vblqueue
4:	move.l  (a0)+,d0
	beq.s   6f
	move.l  a0,-(sp)
	move.l  d0,a1
	jsr     (a1)
	move.l  (sp)+,a0
6:	dbra    d7,4b
5:	movem.l (sp)+,d0-d7/a0-a6
vbl_out:
	addq.w  #1,0x452
	rte

| ---- MFP Timer C (200 Hz system tick) ----
	.globl  timerc
timerc:
	addq.l  #1,0x4ba            | _hz_200
	movem.l d0-d7/a0-a6,-(sp)
	nop
	HLE     0x41                | sound + returns d0=1 every 4th tick
	tst.w   d0
	beq.s   1f
	move.w  0x442,-(sp)         | _timr_ms
	move.l  0x400,a0            | etv_timer
	jsr     (a0)
	addq.l  #2,sp
1:	movem.l (sp)+,d0-d7/a0-a6
	bclr    #5,0xfffffa11
	rte

| ---- MFP ACIA (keyboard/joystick) ----
	.globl  acia
acia:
	movem.l d0-d3/a0-a3,-(sp)
1:	nop
	HLE     0x20                | d2: 0=done 1=call a1 with a0=packet 2=again
	tst.w   d2
	beq.s   2f
	cmp.w   #1,d2
	bne.s   1b
	move.l  a0,-(sp)
	jsr     (a1)
	addq.l  #4,sp
	bra.s   1b
2:	movem.l (sp)+,d0-d3/a0-a3
	bclr    #6,0xfffffa11
	rte

| ---- generic MFP channel stubs (clear in-service, return) ----
	.globl  mfp_stubs
mfp_stubs:
	.irp ch,0,1,2,3,4,5,6,7
	bclr    #\ch,0xfffffa11
	rte
	.endr
	.irp ch,0,1,2,3,4,5,6,7
	bclr    #\ch,0xfffffa0f
	rte
	.endr

| ---- fatal exceptions: one stub per vector 2..11 ----
	.globl  exc_stubs
exc_stubs:
	.irp v,2,3,4,5,6,7,8,9,10,11
	nop
	HLE     0x80+\v
	rte
	.endr
| ---- return target for host-initiated calls into game code ----
	.globl  callret
callret:
	nop
	HLE     0x51
	bra     callret

	.globl  rom_end
rom_end:
