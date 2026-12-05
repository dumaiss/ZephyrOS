; nsgate.asm: native SDK entry contracts and ordered implementation below.

	.module nsgate

	.globl _kos_bind_block
	.globl _kos_unbind_block
	.globl _kos_ns_enum_block
	.globl _kos_chdir_block
	.globl _kos_getcwd_block
	.globl _kos_ipc_raw_call

; Program-owned low gate blocks: bind8,unbind1,enum12,chdir4,getcwd4.
; runtime.asm owns adjacent scratch/raw/CALL storage. All wrappers share this
; serialized section; request pointer fields borrow caller bytes until reply.
	.area _KOS_SDK_DATA

_kos_bind_block::
	.ds	8
_kos_unbind_block::
	.ds	1
_kos_ns_enum_block::
	.ds	12
_kos_chdir_block::
	.ds	4
_kos_getcwd_block::
	.ds	4
