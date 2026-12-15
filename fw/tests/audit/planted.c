/* Must fail the audit: instructions the stick can't run, written by hand. */
int main(void)
{
	__asm__ volatile ("lwl $2, 0($29)" ::: "$2");
	__asm__ volatile ("swr $2, 4($29)" ::: "memory");
	__asm__ volatile (".word 0x7c03e83b" ::: "$3"); /* rdhwr $3, $29 */
	return 0;
}
