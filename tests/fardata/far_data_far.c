/* Test-owned Mk2 CODE overlay: arguments/results while a DATA view is open. */
int far_data_far_sum(int a, int b) __banked
{
    return a + b;
}
