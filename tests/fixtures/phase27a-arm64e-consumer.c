/* Phase 27a consumer: every initializer below makes Clang emit an
 * ARM64_RELOC_AUTHENTICATED_POINTER relocation with a different key,
 * discriminator, address-diversity or addend encoding. The loader must
 * sign each slot with this process's keys; the code then authenticates
 * them with blraaz/autib/autda/autdb before use. */
typedef int (*binop)(int, int);
extern int provider_add(int, int);
extern int provider_mul(int, int);
extern int provider_sub(int, int);
extern const int provider_seed;
extern const int provider_values[4];

#define KEY_IA 0
#define KEY_IB 1
#define KEY_DA 2
#define KEY_DB 3
#define BLEND(p, d) __builtin_ptrauth_blend_discriminator((p), (d))

/* IA key, zero discriminator: the ordinary arm64e C function-pointer ABI. */
binop plain_table[2] = { provider_add, provider_mul };
/* Read-only table: lands in __DATA,__const, still signed at load time. */
binop const const_table[1] = { provider_sub };
/* Explicit keys with constant and address-blended discriminators. */
void *custom_ib = __builtin_ptrauth_sign_constant((void *)provider_mul, KEY_IB, 0x5a5a);
void *custom_ia_addr = __builtin_ptrauth_sign_constant(
    (void *)provider_add, KEY_IA, BLEND(&custom_ia_addr, 0x42));
const int *custom_da = __builtin_ptrauth_sign_constant(&provider_seed, KEY_DA, 0x1234);
const int *custom_db_addr = __builtin_ptrauth_sign_constant(
    &provider_seed, KEY_DB, BLEND(&custom_db_addr, 0x77));
/* Non-zero addend: &provider_values[2] is provider_values + 8. */
const int *custom_da_addend = __builtin_ptrauth_sign_constant(
    &provider_values[2], KEY_DA, 0x0bad);

/* Keys must be integer constant expressions, so re-signing is a macro. */
#define AS_CALL(p, key, disc) \
    ((binop)__builtin_ptrauth_auth_and_resign((p), (key), (disc), KEY_IA, 0))

int fixture_arm64e_entry(void) {
    int v = plain_table[0](1, 1);                               /* 2 */
    int m = AS_CALL(custom_ib, KEY_IB, 0x5a5a)(v, 3);           /* 6 */
    int a = AS_CALL(custom_ia_addr, KEY_IA, BLEND(&custom_ia_addr, 0x42))(m, 4); /* 10 */
    const int *d = __builtin_ptrauth_auth(custom_da, KEY_DA, 0x1234);
    const int *e = __builtin_ptrauth_auth(custom_db_addr, KEY_DB,
                                          BLEND(&custom_db_addr, 0x77));
    const int *f = __builtin_ptrauth_auth(custom_da_addend, KEY_DA, 0x0bad);
    int s = const_table[0](*d, *e);                             /* 0 */
    int p = plain_table[1](*f, 2);                              /* 14 */
    /* 10 + 40 + 0 + 14 = 64; 0x2700 marks the phase 27a fixture. */
    return 0x2700 + a + *d + s + p;
}
