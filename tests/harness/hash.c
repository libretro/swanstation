/* Known answers for the hashes whose values are kept in file names and
 * cache keys: XXH3's 128-bit hash (texture replacement names, shader and
 * pipeline cache keys) and XXH64 (the game code of a disc with no serial).
 * One-shot and streamed in uneven pieces, with and without a seed.
 *
 * usage: hash */
#include <stdio.h>
#include <stddef.h>

#include <encodings/xxh3.h>
#include <encodings/xxh64.h>

struct hash_case
{
   size_t   len;
   uint64_t lo;
   uint64_t hi;
   uint64_t seeded_lo;
   uint64_t seeded_hi;
   uint64_t seeded_64;
};

#define HASH_SEED 0x4242D00CUL

static const struct hash_case hash_cases[] = {
   {     0u, 0x6001C324468D497FULL, 0x99AA06D3014798D8ULL, 0xFBB88459E64B0455ULL, 0x0FCF859B766D5389ULL, 0xE0A34328C8726A6FULL },
   {     1u, 0xB95D064157E4A8B4ULL, 0xDB5934BC0727B16FULL, 0x11C1C13263C69CFAULL, 0x590E866FB3F92387ULL, 0xEEB87887B4417EA5ULL },
   {     3u, 0x4B2BF643AAD9977CULL, 0x66092B7C8199899EULL, 0x4BFBE7AF437CCA07ULL, 0xE6C646417A953B57ULL, 0x3F499D37E99ACBAAULL },
   {     4u, 0x9763CEEDA2EC45CBULL, 0x6BEC23EC42F3A75CULL, 0xC24EDDD74C572D0CULL, 0xCFC8E0214AD60D3DULL, 0x4AE0BA94F4688AA3ULL },
   {     8u, 0xE372B3DB83E06468ULL, 0xE80CB1671D366AC1ULL, 0x59F961EAA12CF7AAULL, 0x05DA355887024DA5ULL, 0xF33A79DF3DFBE4CEULL },
   {     9u, 0xD32696265836142CULL, 0xE43D594DA97A6185ULL, 0x4A93395FB0EAF52DULL, 0x7C5EF3C07EC6F5E2ULL, 0xDF7C516DC0FCB08DULL },
   {    16u, 0xD590454012DFDF3BULL, 0x3B35BA78666C6373ULL, 0x853A99F164D49569ULL, 0xF7BD97EA21684F75ULL, 0x5B4C854F5109D2F5ULL },
   {    17u, 0x84A75D8E2CA8BF3BULL, 0x19066FA6ACB043D5ULL, 0xE9B5E707128EF78FULL, 0xB8DE7AFE8EEC2C20ULL, 0x4BC88AE7B213F4A2ULL },
   {    32u, 0x2E684DA4F5787163ULL, 0x89EED0ACD3847788ULL, 0x06138D1121E38081ULL, 0x329CB13270E57621ULL, 0x16341217546B1C11ULL },
   {    33u, 0x8907607CF17F4BE5ULL, 0xC0F6E8CC6F0DBB7CULL, 0x45CFBF390C91E487ULL, 0x476E911F60841EF0ULL, 0xE11A35617F84E06EULL },
   {    64u, 0x7CA090083835DDD4ULL, 0x8D4EC081AD28E7ADULL, 0x7FD04A234835B32CULL, 0xF4D330950219CC29ULL, 0x5CBB1F0538C29143ULL },
   {    65u, 0x4EFD86332A825BB6ULL, 0x4741DC5A339E5D2EULL, 0xFBBA965F15EC9334ULL, 0x4CA809B39B3E5C17ULL, 0x24F7052D6CDB7823ULL },
   {    96u, 0xD5BE0B070DDE2A48ULL, 0x681925B44F88C9FAULL, 0x278EA5DB650642D3ULL, 0x652E5163CC26349EULL, 0x0D5E5DA6AAFDF9ADULL },
   {    97u, 0x9991E5C9C206EFA3ULL, 0x76488979505AA0F4ULL, 0x46B2F25B23138D04ULL, 0x1B4E076AB20032E5ULL, 0xD754A4BE358F44EBULL },
   {   128u, 0x07546F37FA46327EULL, 0x7DA00D7875416173ULL, 0x549011E19F6379CBULL, 0xD1C71C483EBCEB42ULL, 0xE1F7A7B42CBA7848ULL },
   {   129u, 0x280A49314BDDF7E5ULL, 0x908BA7E6C596874DULL, 0x02022CA434FFE4ADULL, 0xD3A199AD8A79068DULL, 0xA5D210C08407B28CULL },
   {   160u, 0xF93F03CA15EC1EBEULL, 0x07179910EB65DDFCULL, 0x4B45A57B097B38E7ULL, 0x7FBDEA3BB8FEFE1BULL, 0x243FF0E164D71F07ULL },
   {   240u, 0xC4E2041B1E2FA9A6ULL, 0xB7BA761D40ED703DULL, 0xDFB0F3831D05DBF6ULL, 0xDF2E381436B6DDFBULL, 0x394E79AFBEC52105ULL },
   {   241u, 0xE458863EC159B424ULL, 0x1253EABFA3BC7C14ULL, 0xCCAA4D3EBF697AD0ULL, 0x5DB39AF2D9044D83ULL, 0xCC61771861D971A0ULL },
   {   255u, 0xAF38C669BCB70875ULL, 0x996A741E134457F4ULL, 0x320295AFEE35A6EDULL, 0x466E55E73CA65AFBULL, 0xE9B06FFE022B8C05ULL },
   {   256u, 0xF5176BB1392B615DULL, 0xD552A252B84012C3ULL, 0x622E07DD515BE9AAULL, 0xBA72AB5F2947C08AULL, 0xDE20BAEF183F748FULL },
   {  1023u, 0x179D4CA7B3C06B69ULL, 0xB10C6C9DF96FA7A7ULL, 0x70D6C76811D8A5FBULL, 0x881A61C395019A5BULL, 0x3E5715FD351B60ABULL },
   {  1024u, 0xC5EB3B0E7580130FULL, 0x2D7C49AC4E3824B1ULL, 0x52B0F179D0608360ULL, 0x5C4C807F1A45BA17ULL, 0x5FA000A6A12D954CULL },
   {  1025u, 0x40846007943E297DULL, 0x1A0D1E1D34816942ULL, 0x641CDE7508C657F7ULL, 0x3157EA95F8B7519BULL, 0xD118D97E285CF0D9ULL },
   {  4096u, 0x75128AA99AB78BBFULL, 0xD39D31DFA165E1B0ULL, 0xF39CAB32F38F13CFULL, 0xF89438D0690ECC11ULL, 0xE394805F93FF6176ULL },
   { 65536u, 0x6FAC6B85B321BD36ULL, 0x8C4A045AA685AA23ULL, 0x09BC4B6BCEC5EFE2ULL, 0xF87B701E49591A41ULL, 0x0BE04D924D55ED3CULL },
   { 69999u, 0x4F398BEBDDD7AE1CULL, 0x602E7A4F9E6A6FA7ULL, 0xA74656CAA6C61037ULL, 0x25999EF4DEF56DE8ULL, 0xC516ED7935D60D63ULL },
};

static unsigned char hash_input[70000];

static int hash_check(const struct hash_case *c, uint64_t seed,
      uint64_t want_lo, uint64_t want_hi)
{
   xxh3_state_t state;
   uint64_t     lo, hi;
   size_t       off   = 0;
   size_t       piece = 1 + (c->len % 301);

   xxh3_128(hash_input, c->len, seed, &lo, &hi);
   if (lo != want_lo || hi != want_hi)
      return 0;

   xxh3_reset(&state, seed);
   while (off < c->len)
   {
      size_t n = c->len - off < piece ? c->len - off : piece;
      xxh3_update(&state, hash_input + off, n);
      off   += n;
      piece  = piece * 3 + 1;
      if (piece > 5000)
         piece = 7;
   }
   xxh3_digest128(&state, &lo, &hi);
   return lo == want_lo && hi == want_hi;
}

int main(void)
{
   unsigned r    = 12345;
   int      bad  = 0;
   size_t   i;

   for (i = 0; i < sizeof(hash_input); i++)
   {
      r             = r * 1103515245u + 12345u;
      hash_input[i] = (unsigned char)(r >> 16);
   }

   for (i = 0; i < sizeof(hash_cases) / sizeof(hash_cases[0]); i++)
   {
      const struct hash_case *c = &hash_cases[i];
      xxh64_state_t           state;

      if (!hash_check(c, 0, c->lo, c->hi))
      {
         printf("xxh3_128: %lu octets differ\n", (unsigned long)c->len);
         bad++;
      }
      if (!hash_check(c, HASH_SEED, c->seeded_lo, c->seeded_hi))
      {
         printf("xxh3_128: %lu octets differ with a seed\n",
               (unsigned long)c->len);
         bad++;
      }

      xxh64_reset(&state, HASH_SEED);
      xxh64_update(&state, hash_input, c->len / 3);
      xxh64_update(&state, hash_input + c->len / 3, c->len - c->len / 3);
      if (     xxh64(hash_input, c->len, HASH_SEED) != c->seeded_64
            || xxh64_digest(&state)                 != c->seeded_64)
      {
         printf("xxh64: %lu octets differ\n", (unsigned long)c->len);
         bad++;
      }
   }

   if (bad)
      return 1;
   printf("hash: all %lu cases match\n",
         (unsigned long)(sizeof(hash_cases) / sizeof(hash_cases[0])));
   return 0;
}
