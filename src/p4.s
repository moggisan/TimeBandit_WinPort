| 4-player patches for Time Bandit v2.0 (release). Assembled to run at 0x80600.
| Each trampoline does the original work for bandits 1/2 and repeats it for
| bandits 3/4, whose records live in free RAM. Installed only in 4-player mode.

	.equ S1,    0x2023a
	.equ S2,    0x20344
	.equ S3,    0x80000
	.equ S4,    0x80200
	.equ SHOT1, 0x203ce
	.equ SHOT3, 0x80400
	.equ SHOT4, 0x80448
	.equ IN3,   0x80500
	.equ IN4,   0x80501
	.equ FLAG,  0x80502
	.equ RNK3,  0x80504
	.equ RNK4,  0x80505

	.text
	.globl p4_start
p4_start:

| ---- main per-bandit update (input, state machine)       site 0x23cbc
	.globl t_main
t_main:
	lea     S1,a6
	jsr     0x23cca
	lea     S3,a6
	jsr     0x23cca
	lea     S4,a6
	jsr     0x23cca
	jmp     0x23cc4

| ---- spawn at level start (d7 = start position index)    site 0x25f90
	.globl t_spawn
t_spawn:
	lea     S1,a6
	jsr     0x25faa
	moveq   #0,d7
	lea     S3,a6
	jsr     0x25faa
	moveq   #4,d7
	lea     S4,a6
	jsr     0x25faa
	jmp     0x25f98

| ---- per-bandit timers                                     site 0x27774
	.globl t_timers
t_timers:
	lea     S1,a6
	jsr     0x27786
	lea     S3,a6
	jsr     0x27786
	lea     S4,a6
	jsr     0x27786
	jmp     0x2777c

| ---- monsters touching a bandit (a5 = bandit, a4 = partner) site 0x2747c
	.globl t_touch
t_touch:
	lea     S2,a4
	lea     S1,a5
	jsr     0x27496
	lea     S1,a4
	lea     S3,a5
	jsr     0x27496
	lea     S2,a4
	lea     S4,a5
	jsr     0x27496
	jmp     0x2748a

| ---- firing (a5 = bandit, a6 = its shot, d7 = owner)       site 0x27118
	.globl t_fire
t_fire:
	lea     S1,a5
	lea     SHOT1,a6
	moveq   #0,d7
	jsr     0x27136
	lea     S3,a5
	lea     SHOT3,a6
	moveq   #0,d7
	jsr     0x27136
	lea     S4,a5
	lea     SHOT4,a6
	moveq   #1,d7
	jsr     0x27136
	jmp     0x27128

| ---- shots flying / hitting                                 site 0x27192
	.globl t_shots
t_shots:
	lea     SHOT1,a6
	lea     S1,a5
	moveq   #1,d7
	jsr     0x271b0
	lea     SHOT3,a6
	lea     S3,a5
	moveq   #1,d7
	jsr     0x271b0
	lea     SHOT4,a6
	lea     S4,a5
	moveq   #1,d7
	jsr     0x271b0
	jmp     0x271a2

| ---- "has any bandit visited this spot"                     site 0x26ee8
	.globl t_visited
t_visited:
	lea     S1,a0
	jsr     0x26efa
	tst.w   d0
	bpl.s   1f
	lea     S3,a0
	jsr     0x26efa
	tst.w   d0
	bpl.s   1f
	lea     S4,a0
	jsr     0x26efa
	tst.w   d0
	bpl.s   1f
	jmp     0x26ef4
1:	rts

| ---- movement, map tile handling, camera for each bandit    site 0x23f3c
	.globl t_pairs
t_pairs:
	lea     S1,a6
	jsr     0x23fb8
	lea     S1,a6
	lea     S2,a4
	jsr     0x2422e
	lea     S1,a6
	jsr     0x24ef6
	lea     S2,a6
	jsr     0x23fb8
	lea     S2,a6
	lea     S1,a4
	jsr     0x2422e
	lea     S2,a6
	jsr     0x24ef6
	lea     S3,a6
	jsr     0x23fb8
	lea     S3,a6
	lea     S1,a4
	jsr     0x2422e
	lea     S3,a6
	jsr     0x24ef6
	lea     S4,a6
	jsr     0x23fb8
	lea     S4,a6
	lea     S2,a4
	jsr     0x2422e
	lea     S4,a6
	jsr     0x24ef6
	rts

| ---- monsters pick which bandit to chase                    site 0x26d60
	.globl t_target
t_target:
	moveq   #0,d0
	move.b  0x2177d,d0
	lsr.w   #5,d0
	and.w   #3,d0
	lsl.w   #2,d0
	lea     tgt_tab(pc),a0
	move.l  (a0,d0.w),a0
	tst.w   (a0)
	bpl.s   1f
	lea     S1,a0
1:	jmp     0x26d7a
tgt_tab:
	.long   S1, S2, S3, S4

| ---- game start: set up bandits 3 and 4 too                 site 0x268bc
	.globl t_init
t_init:
	clr.w   S1
	jsr     0x268c2
	move.w  #-1,SHOT3
	move.w  #-1,SHOT4
	tst.w   FLAG
	beq     9f
	tst.w   S2
	bmi     9f
	lea     S3,a0
	move.w  #255,d0
1:	clr.l   (a0)+
	dbf     d0,1b
	lea     S3,a0
	move.w  #4,62(a0)
	move.l  #0x97000,96(a0)
	move.l  #0x5a538,100(a0)
	move.w  #0x0237,10(a0)
	jsr     0x26930
	cmp.w   #2,FLAG                 | FLAG = extra bandits: 1 (3 players) or 2 (4 players)
	blt.s   8f
	lea     S4,a0
	move.w  #5,62(a0)
	move.l  #0x97900,96(a0)
	move.l  #0x5a538,100(a0)
	move.w  #0x0251,10(a0)
	jsr     0x26930
	move.w  #-1,SHOT3
	move.w  #-1,SHOT4
	rts
8:	move.w  #-1,S4
	move.w  #-1,SHOT3
	move.w  #-1,SHOT4
	rts
9:	move.w  #-1,S3
	move.w  #-1,S4
	rts

| ---- revive                                                 site 0x243ac
	.globl t_revive
t_revive:
	tst.w   S1
	bne.s   1f
	move.w  #1,S1
1:	tst.w   S2
	bne.s   2f
	move.w  #1,S2
2:	tst.w   S3
	bne.s   3f
	move.w  #1,S3
3:	tst.w   S4
	bne.s   4f
	move.w  #1,S4
4:	jmp     0x248aa

| ---- "everyone" check                                       site 0x25102
	.globl t_all
t_all:
	tst.w   S1
	beq.s   1f
	tst.w   S2
	beq.s   1f
	tst.w   S3
	beq.s   1f
	tst.w   S4
	beq.s   1f
	jmp     0x25112
1:	rts

| ---- controller types 4 and 5 = bandits 3 and 4             site 0x23dd8
	.globl t_disp
t_disp:
	cmp.w   #4,d0
	beq.s   1f
	cmp.w   #5,d0
	beq.s   2f
	lsl.w   #2,d0
	lea     0x23de6,a0
	move.l  (a0,d0.w),a0
	jmp     (a0)
1:	move.b  IN3,d0
	bra.s   3f
2:	move.b  IN4,d0
3:	smi     0x21759
	and.w   #15,d0
	lea     0x23e16,a0
	move.b  (a0,d0.w),d0
	ext.w   d0
	move.w  d0,0x21756
	rts

| ---- high scores at game over (a5 = prompt text)            site 0x27b8c
	.globl t_hs
t_hs:
	lea     S1,a6
	lea     0x22546,a5
	jsr     0x27ba6
	lea     S3,a6
	lea     hs3(pc),a5
	jsr     0x27ba6
	lea     S4,a6
	lea     hs4(pc),a5
	jsr     0x27ba6
	jmp     0x27b9a
hs3:	.byte   3,0,0xbb,2,0x4f,5
	.ascii  "CONGRATULATIONS PLAYER "
	.byte   2,0x1f
	.ascii  "THREE"
	.byte   2,0x4f
	.ascii  "! YOUR NAME?"
	.byte   0
hs4:	.byte   3,0,0xbb,2,0x4f,5
	.ascii  "CONGRATULATIONS, PLAYER "
	.byte   2,0x1f
	.ascii  "FOUR"
	.byte   2,0x4f
	.ascii  "! YOUR NAME?"
	.byte   0
	.even

| ---- draw the other bandits (all of them, not just one partner) and shots 3/4
|      a1 = bandit whose view is being drawn                    site 0x23730
	.globl t_draw
t_draw:
	addq.l  #4,sp                   | the partner the caller passed: drawn below anyway
	lea     S3,a2                   | enemies near bandits 3/4 count as seen too (see keep)
	bsr     keep
	lea     S4,a2
	bsr     keep
	lea     dlist(pc),a0
	move.l  a0,-(sp)
1:	move.l  (sp),a0
	move.l  (a0)+,d0
	beq.s   5f
	move.l  a0,(sp)
	move.l  d0,a2
	cmp.l   a1,a2
	beq.s   1b
	bsr.s   dband
	bra.s   1b
5:	move.l  a1,a2                   | the viewer's own bandit again, on top of the others
	bsr.s   dband
	move.l  #SHOT3,(sp)
	bsr     dshot
	move.l  #SHOT4,(sp)
	bsr     dshot
	addq.l  #4,sp
	jmp     0x23798

| one bandit a2 in the view of bandit a1 (the game's partner-drawing steps, 0x23732)
dband:	tst.w   (a2)
	bmi.s   9f
	move.w  34(a2),d0
	sub.w   22(a1),d0
	cmp.w   #-4,d0
	ble.s   9f
	cmp.w   0x21766,d0
	bge.s   9f
	move.w  36(a2),d1
	sub.w   24(a1),d1
	cmp.w   #-4,d1
	ble.s   9f
	cmp.w   0x21768,d1
	bge.s   9f
	move.l  86(a2),a6
	move.l  90(a2),a4
	move.l  0x21cc2,a5
	add.w   108(a1),a5
	move.l  a1,-(sp)
	lea     0x5a438,a3
	move.w  128(a2),d2
	neg.w   d2
	lea     0x22524,a0
	move.b  20(a0,d2.w),d2       | 0x14: the game's materialise table, 0 = fully visible
	ext.w   d2
	lsl.w   #5,d2
	add.w   d2,a3
	jsr     0x238ae
	move.l  (sp)+,a1
9:	rts

| one shot object: same steps as the game's object loop (0x237ae)
dshot:	move.l  4(sp),a3
	move.l  a1,a2
	tst.w   (a3)
	bmi     9f
	move.w  8(a3),d0
	sub.w   22(a2),d0
	cmp.w   #-4,d0
	ble     9f
	cmp.w   0x21766,d0
	bge     9f
	move.w  10(a3),d1
	sub.w   24(a2),d1
	cmp.w   #-4,d1
	ble     9f
	cmp.w   0x21768,d1
	bge     9f
	move.l  38(a3),a4
	move.l  42(a3),a6
2:	move.w  18(a3),d7
	lsl.w   #3,d7
	add.w   14(a3),d7
	move.l  34(a3),a0
	move.b  0(a0,d7.w),d7
	bpl.s   3f
	clr.w   14(a3)
	bra.s   2b
3:	ext.w   d7
	lsl.w   #5,d7
	add.w   d7,a4
	lsl.w   #2,d7
	add.w   d7,a6
	move.l  0x21cc2,a5
	add.w   108(a2),a5
	move.w  56(a3),d7
	lsl.w   #5,d7
	move.l  a1,-(sp)
	move.l  a3,-(sp)
	lea     0x5a438,a3
	add.w   d7,a3
	jsr     0x238ae
	move.l  (sp)+,a3
	move.l  (sp)+,a1
	clr.w   50(a3)
9:	addq.w  #1,50(a3)
	rts
	.even
| The game removes an enemy nobody has seen for 225 frames (+50 counts frames since it was
| last in a view; the object loop after this clears it for what the viewer sees and adds 1 to
| all), and lets only recently seen ones multiply. It only looks through bandits 1 and 2's
| views, so enemies around 3 and 4 faded away. Do the same check for them: clear the count of
| every object inside bandit a2's view window (same window and test as the game's loop).
keep:	tst.w   (a2)
	bmi.s   9f
	movem.l d0-d3/a3,-(sp)
	lea     SHOT1,a3
	moveq   #62,d3
1:	tst.w   (a3)
	bmi.s   2f
	move.w  8(a3),d0
	sub.w   22(a2),d0
	cmp.w   #-4,d0
	ble.s   2f
	cmp.w   0x21766,d0
	bge.s   2f
	move.w  10(a3),d1
	sub.w   24(a2),d1
	cmp.w   #-4,d1
	ble.s   2f
	cmp.w   0x21768,d1
	bge.s   2f
	clr.w   50(a3)
2:	lea     72(a3),a3
	dbf     d3,1b
	movem.l (sp)+,d0-d3/a3
9:	rts
	.even
dlist:	.long   S1,S2,S3,S4,0

| ---- rank ("PSYCHOTIC (50)" etc.) for bandits 3/4: the game only updates bandits 1/2.
|      Run its rank step for 3 and 4 too, drawing into scratch memory (their status block is
|      drawn separately); note when it would have printed (+124 cleared) so it gets shown.
|                                                                site 0x278a6
	.globl t_rank
t_rank:
	lea     S2,a6
	jsr     0x278ac
	tst.w   FLAG
	beq.s   9f
	move.l  0x21cc2,-(sp)
	move.l  0x21cc6,-(sp)
	move.l  #0xa0000,0x21cc2
	move.l  #0xa0000,0x21cc6
	move.w  0x21732,-(sp)
	lea     S3,a6
	jsr     0x278ac
	tst.w   124(a6)
	bne.s   1f
	st      RNK3
1:	lea     S4,a6
	jsr     0x278ac
	tst.w   124(a6)
	bne.s   2f
	st      RNK4
2:	move.w  (sp)+,0x21732
	move.l  (sp)+,0x21cc6
	move.l  (sp)+,0x21cc2
9:	rts

| ---- hurt flash: the game flashes the background in a bandit's colour for two frames
|      after it is hit (+110 is set to -2), but only looks at bandits 1 (yellow) and 2 (cyan).
|      Same for bandit 3 (red) and 4 (green).                     site 0x2572a
	.globl t_flash
t_flash:
	tst.w   S3+110
	bpl.s   1f
	move.w  #0x700,0x21c74
	addq.w  #1,S3+110
1:	tst.w   S4+110
	bpl.s   2f
	move.w  #0x070,0x21c74
	addq.w  #1,S4+110
2:	tst.w   0x21798                 | the replaced instruction; the game branches on it next
	jmp     0x25730

	.globl p4_end
p4_end:
