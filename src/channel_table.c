#include "channel_table.h"

const channel_info_t channel_table_24[] = {
    {  1, 2412, BAND_2_4_GHZ },
    {  2, 2417, BAND_2_4_GHZ },
    {  3, 2422, BAND_2_4_GHZ },
    {  4, 2427, BAND_2_4_GHZ },
    {  5, 2432, BAND_2_4_GHZ },
    {  6, 2437, BAND_2_4_GHZ },
    {  7, 2442, BAND_2_4_GHZ },
    {  8, 2447, BAND_2_4_GHZ },
    {  9, 2452, BAND_2_4_GHZ },
    { 10, 2457, BAND_2_4_GHZ },
    { 11, 2462, BAND_2_4_GHZ },
    { 12, 2467, BAND_2_4_GHZ },
    { 13, 2472, BAND_2_4_GHZ },
    { 14, 2484, BAND_2_4_GHZ },
};

const size_t channel_table_24_count = sizeof(channel_table_24) / sizeof(channel_table_24[0]);

const channel_info_t channel_table_5[] = {
    {  36, 5180, BAND_5_GHZ },  /* UNII-1 */
    {  40, 5200, BAND_5_GHZ },
    {  44, 5220, BAND_5_GHZ },
    {  48, 5240, BAND_5_GHZ },
    {  52, 5260, BAND_5_GHZ },  /* UNII-2 (DFS) */
    {  56, 5280, BAND_5_GHZ },
    {  60, 5300, BAND_5_GHZ },
    {  64, 5320, BAND_5_GHZ },
    { 100, 5500, BAND_5_GHZ },  /* UNII-2e (DFS) */
    { 104, 5520, BAND_5_GHZ },
    { 108, 5540, BAND_5_GHZ },
    { 112, 5560, BAND_5_GHZ },
    { 116, 5580, BAND_5_GHZ },
    { 120, 5600, BAND_5_GHZ },
    { 124, 5620, BAND_5_GHZ },
    { 128, 5640, BAND_5_GHZ },
    { 132, 5660, BAND_5_GHZ },
    { 136, 5680, BAND_5_GHZ },
    { 140, 5700, BAND_5_GHZ },
    { 144, 5720, BAND_5_GHZ },
    { 149, 5745, BAND_5_GHZ },  /* UNII-3 */
    { 153, 5765, BAND_5_GHZ },
    { 157, 5785, BAND_5_GHZ },
    { 161, 5805, BAND_5_GHZ },
    { 165, 5825, BAND_5_GHZ },
    { 169, 5845, BAND_5_GHZ },  /* UNII-4: in no regdomain range, so never a candidate */
    { 173, 5865, BAND_5_GHZ },
    { 177, 5885, BAND_5_GHZ },
};

const size_t channel_table_5_count = sizeof(channel_table_5) / sizeof(channel_table_5[0]);

const channel_info_t *channel_table_find(uint16_t freq_mhz)
{
    for (size_t i = 0; i < channel_table_24_count; i++) {
        if (channel_table_24[i].center_freq_mhz == freq_mhz) {
            return &channel_table_24[i];
        }
    }
    for (size_t i = 0; i < channel_table_5_count; i++) {
        if (channel_table_5[i].center_freq_mhz == freq_mhz) {
            return &channel_table_5[i];
        }
    }
    return NULL;
}

int channel_table_is_dfs(uint8_t channel)
{
    return channel >= 52 && channel <= 144;
}
