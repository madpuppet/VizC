; The start of a VizC program for --target amiga (vasm, Motorola syntax), from MadUAE's project template.
;
; Linked first (section .maduae_entry, see link.ld): an Amiga executable starts at the first byte of its first hunk, whether
; AmigaOS (LoadSeg) or MadUAE's trackloader bootblock loaded it. On entry a6 doesn't matter: ExecBase is read from address 4.
;
; 1. tells MadUAE where the sections were loaded, so the debugger can map the ELF debug info onto the running program
;    (three word writes to $dff1fe, the custom chips' NO-OP register: harmless on a real Amiga)
; 2. keeps the command line, which AmigaDOS passes in a0 and d0, for vizrt_amiga.c
; 3. runs C++ static constructors (.init_array)
; 4. calls main() and returns its result in d0 (the AmigaOS return code; the trackloader bootblock ignores it)

	section	.maduae_entry,code
	cnop	0,4

	xdef	_start
	xdef	SysBase
	xdef	__mdbg_text
	xdef	vizc_command
	xdef	vizc_command_size
	xref	main
	xref	__init_array_start
	xref	__init_array_end

_start:
__mdbg_text:
	movem.l	d2-d7/a2-a6,-(sp)
	move.l	4.w,a6
	move.l	a6,SysBase
	move.l	a0,vizc_command
	move.l	d0,vizc_command_size

	; report the debug info block to MadUAE: 'MA', address high word, address low word
	move.l	#__mdbg_info,d0
	move.w	#$4d41,$dff1fe
	swap	d0
	move.w	d0,$dff1fe
	swap	d0
	move.w	d0,$dff1fe

	; C++ static constructors
	lea	__init_array_start,a2
	lea	__init_array_end,a3
.ctors:	cmp.l	a3,a2
	beq.s	.main
	move.l	(a2)+,a0
	jsr	(a0)
	bra.s	.ctors

.main:	jsr	main
	movem.l	(sp)+,d2-d7/a2-a6
	rts

; The debug info block MadUAE reads: 'MDBG', version, count, then the runtime address of a marker at the start of each
; section, in the order MadUAE expects: code, data, chip data, bss (UaeBridge::HoldForProgramInfo, SourceFileManager).
	section	.data,data
	cnop	0,4
__mdbg_data:
__mdbg_info:
	dc.l	'MDBG'
	dc.w	1,4
	dc.l	__mdbg_text,__mdbg_data,__mdbg_chip,__mdbg_bss

	section	.MEMF_CHIP,data
	cnop	0,4
__mdbg_chip:
	dc.w	0

	section	.bss,bss
	cnop	0,4
__mdbg_bss:
SysBase:
	ds.l	1
vizc_command:
	ds.l	1
vizc_command_size:
	ds.l	1
