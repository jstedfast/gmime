/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */
/*  GMime
 *  Copyright (C) Jeffrey Stedfast
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public License
 *  as published by the Free Software Foundation; either version 2.1
 *  of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free
 *  Software Foundation, 51 Franklin Street, Fifth Floor, Boston, MA
 *  02110-1301, USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <string.h>
#include <gio/gio.h>

#include "gmime-dkim-backend-private.h"

#if defined (HAVE_DKIM_GNUTLS)
#include <gnutls/abstract.h>
#include <gnutls/x509.h>
#elif defined (HAVE_DKIM_OPENSSL)
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/provider.h>
#include <openssl/rsa.h>
#endif

struct _GMimeDkimPublicKey {
	gatomicrefcount refs;
	GMutex mutex;
	GBytes *bytes;
	gboolean ed25519;
#if defined (HAVE_DKIM_GNUTLS)
	gnutls_pubkey_t native;
#elif defined (HAVE_DKIM_OPENSSL)
	EVP_PKEY *native;
	EVP_KEYMGMT *method;
#endif
};

void
_g_mime_dkim_public_key_unref (GMimeDkimPublicKey *key)
{
	if (!g_atomic_ref_count_dec (&key->refs))
		return;

#if defined (HAVE_DKIM_GNUTLS)
	gnutls_pubkey_deinit (key->native);
#elif defined (HAVE_DKIM_OPENSSL)
	EVP_PKEY_free (key->native);
	EVP_KEYMGMT_free (key->method);
#endif
	g_clear_pointer (&key->bytes, g_bytes_unref);
	g_mutex_clear (&key->mutex);
	g_free (key);
}

#if defined (HAVE_DKIM_GNUTLS) || defined (HAVE_DKIM_OPENSSL)
/* Cache key material, never DNS answers or record policy. Oversized keys
 * remain usable, but cannot cause unbounded process-wide retention. */
#define PUBLIC_KEY_CACHE_SIZE 64
#define PUBLIC_KEY_CACHE_MAX_BYTES 3072

static GMutex public_key_cache_mutex;
static GMimeDkimPublicKey *public_key_cache[PUBLIC_KEY_CACHE_SIZE];

static GMimeDkimPublicKey *public_key_import (gboolean ed25519, GBytes *bytes,
					    gboolean *weak_key, GError **error);

#if defined (HAVE_DKIM_OPENSSL)
static EVP_KEYMGMT *
cache_method (gboolean ed25519)
{
	EVP_KEYMGMT *method;

	/* Do not retain application-owned contexts or bypass FIPS import checks.
	 * Fetch on every use so changed default properties/providers take effect. */
	if (OSSL_LIB_CTX_set0_default (NULL) != OSSL_LIB_CTX_get0_global_default () ||
	    EVP_default_properties_is_fips_enabled (NULL))
		return NULL;

	method = EVP_KEYMGMT_fetch (NULL, ed25519 ? "ED25519" : "RSA", NULL);

	if (method && strcmp (OSSL_PROVIDER_get0_name (EVP_KEYMGMT_get0_provider (method)), "default")) {
		EVP_KEYMGMT_free (method);
		method = NULL;
	}

	return method;
}
#endif

static GMimeDkimPublicKey *
public_key_new (gboolean ed25519, GBytes *bytes)
{
	GMimeDkimPublicKey *key = g_new0 (GMimeDkimPublicKey, 1);
	gboolean cacheable;

	g_atomic_ref_count_init (&key->refs);
	g_mutex_init (&key->mutex);
	key->ed25519 = ed25519;

#if defined (HAVE_DKIM_GNUTLS)
	cacheable = !gnutls_fips140_mode_enabled ();
#else
	key->method = cache_method (ed25519);
	cacheable = key->method != NULL;
#endif
	if (cacheable && g_bytes_get_size (bytes) <= PUBLIC_KEY_CACHE_MAX_BYTES) {
		/* A small GBytes slice can otherwise retain a much larger allocation. */
		key->bytes = g_bytes_new (g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes));
	}

	return key;
}

GMimeDkimPublicKey *
_g_mime_dkim_public_key_get (gboolean ed25519, GBytes *bytes, gboolean *weak_key, GError **error)
{
	GMimeDkimPublicKey *key = NULL, *old;
	guint slot = 0;
	gboolean cacheable = g_bytes_get_size (bytes) <= PUBLIC_KEY_CACHE_MAX_BYTES;
#if defined (HAVE_DKIM_OPENSSL)
	EVP_KEYMGMT *method = cacheable ? cache_method (ed25519) : NULL;

	cacheable = method != NULL;
#else
	cacheable = cacheable && !gnutls_fips140_mode_enabled ();
#endif

	if (cacheable) {
		slot = (g_bytes_hash (bytes) ^ (ed25519 ? 1 : 0)) % PUBLIC_KEY_CACHE_SIZE;
		g_mutex_lock (&public_key_cache_mutex);
		key = public_key_cache[slot];

		if (key && key->ed25519 == ed25519 && g_bytes_equal (key->bytes, bytes)
#if defined (HAVE_DKIM_OPENSSL)
		    && key->method == method
#endif
		    ) {
			g_atomic_ref_count_inc (&key->refs);
		} else {
			key = NULL;
		}

		g_mutex_unlock (&public_key_cache_mutex);
	}

#if defined (HAVE_DKIM_OPENSSL)
	EVP_KEYMGMT_free (method);
#endif
	if (key)
		return key;

	if (!(key = public_key_import (ed25519, bytes, weak_key, error)))
		return NULL;

	if (cacheable && key->bytes) {
		g_mutex_lock (&public_key_cache_mutex);
		old = public_key_cache[slot];
		g_atomic_ref_count_inc (&key->refs);
		public_key_cache[slot] = key;
		g_mutex_unlock (&public_key_cache_mutex);

		if (old)
			_g_mime_dkim_public_key_unref (old);
	}

	return key;
}

/* Only accept a single unencrypted PKCS#8 or traditional RSA PEM block.
 * In particular, never ask a provider to prompt for a passphrase or try
 * the empty password when presented with encrypted key material. */
static gboolean
valid_pem (GBytes *bytes)
{
	const char *data, *begin, *end;
	gsize len;

	data = g_bytes_get_data (bytes, &len);

	while (len && g_ascii_isspace (*data)) {
		data++;
		len--;
	}

	while (len && g_ascii_isspace (data[len - 1]))
		len--;

	begin = "-----BEGIN PRIVATE KEY-----";
	end = "-----END PRIVATE KEY-----";

	if (len < strlen (begin) || memcmp (data, begin, strlen (begin)) != 0) {
		begin = "-----BEGIN RSA PRIVATE KEY-----";
		end = "-----END RSA PRIVATE KEY-----";
	}

	if (len <= strlen (begin) + strlen (end) || len > G_MAXINT ||
	    memcmp (data, begin, strlen (begin)) != 0 ||
	    memcmp (data + len - strlen (end), end, strlen (end)) != 0)
		return FALSE;

	data += strlen (begin);
	len -= strlen (begin) + strlen (end);

	while (len--) {
		char c = *data++;
		if (!g_ascii_isalnum (c) && !g_ascii_isspace (c) && c != '+' && c != '/' && c != '=')
			return FALSE;
	}

	return g_bytes_get_size (bytes) <= G_MAXINT;
}

/* Read one definite-length DER value. Check the entire outer sequence so
 * a provider accepting trailing bytes cannot silently select a prefix. */
static gboolean
read_der (const guint8 **src, gsize *left, guint8 tag, const guint8 **value, gsize *size)
{
	const guint8 *p = *src;
	gsize n = *left, len;

	if (n < 2 || *p++ != tag)
		return FALSE;

	len = *p++;
	n -= 2;

	if (len & 0x80) {
		gsize count = len & 0x7f;

		if (!count || count > sizeof (gsize) || count > n || !*p)
			return FALSE;

		n -= count;
		len = 0;

		while (count--)
			len = (len << 8) | *p++;

		if (len < 128)
			return FALSE;
	}

	if (len > n)
		return FALSE;

	*value = p;
	*size = len;
	*src = p + len;
	*left = n - len;

	return TRUE;
}

static gboolean
rsa_sequence (GBytes *key, const guint8 **seq, gsize *len)
{
	gsize left;
	const guint8 *p = g_bytes_get_data (key, &left);

	return left <= G_MAXINT && read_der (&p, &left, 0x30, seq, len) && !left && *len > 0;
}

static void
invalid_key (GError **error)
{
	/* Never include key material in diagnostics. RFC 8301 section 3.2
	 * requires rejecting RSA keys below 1024 bits, including for verification. */
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			     "Invalid DKIM key (expected Ed25519 or RSA of at least 1024 bits for the selected algorithm)");
}
#endif

void
_g_mime_dkim_public_key_cache_clear (void)
{
#if defined (HAVE_DKIM_GNUTLS) || defined (HAVE_DKIM_OPENSSL)
	GMimeDkimPublicKey *keys[PUBLIC_KEY_CACHE_SIZE];

	g_mutex_lock (&public_key_cache_mutex);
	memcpy (keys, public_key_cache, sizeof keys);
	memset (public_key_cache, 0, sizeof public_key_cache);
	g_mutex_unlock (&public_key_cache_mutex);

	for (guint i = 0; i < PUBLIC_KEY_CACHE_SIZE; i++) {
		if (keys[i])
			_g_mime_dkim_public_key_unref (keys[i]);
	}
#endif
}

#if defined (HAVE_DKIM_GNUTLS)

static gboolean
valid_key (gboolean ed25519, int type, unsigned int bits)
{
	return ed25519 ? type == GNUTLS_PK_EDDSA_ED25519 : type == GNUTLS_PK_RSA && bits >= 1024;
}

GBytes *
_g_mime_dkim_sign_digest (gboolean ed25519, GBytes *pem, const guint8 digest[32], GError **error)
{
	gnutls_datum_t in, hash = { (unsigned char *) digest, 32 }, sig = { NULL, 0 };
	gnutls_privkey_t key = NULL;
	GBytes *result = NULL;
	unsigned int bits = 0;
	int type, ret;

	if (!valid_pem (pem)) {
		invalid_key (error);
		return NULL;
	}

	in.data = (unsigned char *) g_bytes_get_data (pem, NULL);
	in.size = (unsigned int) g_bytes_get_size (pem);

	if (gnutls_privkey_init (&key) < 0)
		goto failed;

	if (gnutls_privkey_import_x509_raw (key, &in, GNUTLS_X509_FMT_PEM, NULL, 0) < 0) {
		invalid_key (error);
		goto done;
	}

	type = gnutls_privkey_get_pk_algorithm (key, &bits);

	if (!valid_key (ed25519, type, bits)) {
		invalid_key (error);
		goto done;
	}

	/* RFC 8463 section 3: the SHA-256 digest is the message to pure
	 * Ed25519, NOT Ed25519ph. RSA uses the same precomputed digest in
	 * a SHA-256 DigestInfo (RSASSA-PKCS1-v1_5), without hashing again. */
	if (ed25519)
		ret = gnutls_privkey_sign_data2 (key, GNUTLS_SIGN_EDDSA_ED25519, 0, &hash, &sig);
	else
		ret = gnutls_privkey_sign_hash2 (key, GNUTLS_SIGN_RSA_SHA256, 0, &hash, &sig);

	if (ret < 0)
		goto failed;

	result = g_bytes_new_with_free_func (sig.data, sig.size, gnutls_free, sig.data);
	goto done;

failed:
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "DKIM signing failed");

done:
	if (key)
		gnutls_privkey_deinit (key);

	return result;
}

static gboolean
import_public_key (gnutls_pubkey_t key, gboolean ed25519, GBytes *bytes)
{
	gnutls_datum_t data, modulus, exponent;
	const guint8 *seq, *m, *e;
	gsize len, mlen, elen;

	if (g_bytes_get_size (bytes) > G_MAXINT)
		return FALSE;

	data.data = (unsigned char *) g_bytes_get_data (bytes, NULL);
	data.size = (unsigned int) g_bytes_get_size (bytes);

	/* RFC 8463 section 4.2: p= is a raw 32-byte Ed25519 public key,
	 * not the DER SubjectPublicKeyInfo often exported by key tools. */
	if (ed25519)
		return data.size == 32 && gnutls_pubkey_import_ecc_raw (key, GNUTLS_ECC_CURVE_ED25519, &data, NULL) >= 0;

	/* RFC 6376 section 3.6.1 describes a bare PKCS#1 RSAPublicKey.
	 * Deployed DNS records (and RFC 8463 Appendix A) commonly wrap it
	 * in SubjectPublicKeyInfo (see erratum 3017). Neither format is an
	 * X.509 certificate. */
	if (!rsa_sequence (bytes, &seq, &len))
		return FALSE;

	if (*seq != 0x02)
		return gnutls_pubkey_import (key, &data, GNUTLS_X509_FMT_DER) >= 0;

	if (!read_der (&seq, &len, 0x02, &m, &mlen) || !mlen || (*m & 0x80) ||
	    !read_der (&seq, &len, 0x02, &e, &elen) || !elen || (*e & 0x80) || len)
		return FALSE;

	modulus.data = (unsigned char *) m;
	modulus.size = (unsigned int) mlen;
	exponent.data = (unsigned char *) e;
	exponent.size = (unsigned int) elen;

	return gnutls_pubkey_import_rsa_raw (key, &modulus, &exponent) >= 0;
}

static GMimeDkimPublicKey *
public_key_import (gboolean ed25519, GBytes *bytes, gboolean *weak_key, GError **error)
{
	GMimeDkimPublicKey *result;
	gnutls_pubkey_t key;
	unsigned int bits = 0;
	int type;

	if (gnutls_pubkey_init (&key) < 0) {
		g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot initialize DKIM verifier");
		return NULL;
	}

	if (!import_public_key (key, ed25519, bytes)) {
		invalid_key (error);
		goto invalid;
	}

	type = gnutls_pubkey_get_pk_algorithm (key, &bits);

	if (!valid_key (ed25519, type, bits)) {
		if (weak_key)
			*weak_key = !ed25519 && type == GNUTLS_PK_RSA && bits > 0 && bits < 1024;
		invalid_key (error);
		goto invalid;
	}

	result = public_key_new (ed25519, bytes);
	result->native = key;

	return result;

invalid:
	gnutls_pubkey_deinit (key);

	return NULL;
}

gboolean
_g_mime_dkim_verify_digest_full (gboolean ed25519, GBytes *bytes, const guint8 digest[32],
				 GBytes *signature, gboolean *weak_key, GError **error)
{
	gnutls_datum_t hash = { (unsigned char *) digest, 32 }, sig;
	GMimeDkimPublicKey *key;
	unsigned int bits = 0;
	gboolean ok = FALSE;
	int ret;

	if (!(key = _g_mime_dkim_public_key_get (ed25519, bytes, weak_key, error)))
		return FALSE;

	/* Native handles can maintain lazy state; never use one concurrently.
	 * Other keys and cache misses remain independent of this lock. */
	g_mutex_lock (&key->mutex);
	gnutls_pubkey_get_pk_algorithm (key->native, &bits);

	if (g_bytes_get_size (signature) != (ed25519 ? 64 : (bits + 7) / 8))
		goto done;

	sig.data = (unsigned char *) g_bytes_get_data (signature, NULL);
	sig.size = (unsigned int) g_bytes_get_size (signature);

	if (ed25519)
		ret = gnutls_pubkey_verify_data2 (key->native, GNUTLS_SIGN_EDDSA_ED25519, 0, &hash, &sig);
	else
		ret = gnutls_pubkey_verify_hash2 (key->native, GNUTLS_SIGN_RSA_SHA256, 0, &hash, &sig);

	ok = ret >= 0;

	if (!ok && ret != GNUTLS_E_PK_SIG_VERIFY_FAILED)
		g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "DKIM verification failed");

done:
	g_mutex_unlock (&key->mutex);
	_g_mime_dkim_public_key_unref (key);

	return ok;
}

#elif defined (HAVE_DKIM_OPENSSL)

static int
no_password (char *buf, int size, int rwflag, void *data)
{
	return -1;
}

static gboolean
valid_key (gboolean ed25519, EVP_PKEY *key)
{
	return key && (ed25519 ? EVP_PKEY_base_id (key) == EVP_PKEY_ED25519 :
		       EVP_PKEY_base_id (key) == EVP_PKEY_RSA && EVP_PKEY_bits (key) >= 1024);
}

static EVP_PKEY_CTX *
rsa_context (EVP_PKEY *key, gboolean signing)
{
	EVP_PKEY_CTX *ctx = signing ? EVP_PKEY_CTX_new (key, NULL) : EVP_PKEY_CTX_new_from_pkey (NULL, key, NULL);

	if (!ctx || (signing ? EVP_PKEY_sign_init (ctx) : EVP_PKEY_verify_init (ctx)) <= 0 ||
	    EVP_PKEY_CTX_set_rsa_padding (ctx, RSA_PKCS1_PADDING) <= 0 ||
	    EVP_PKEY_CTX_set_signature_md (ctx, EVP_sha256 ()) <= 0) {
		EVP_PKEY_CTX_free (ctx);
		return NULL;
	}

	return ctx;
}

GBytes *
_g_mime_dkim_sign_digest (gboolean ed25519, GBytes *pem, const guint8 digest[32], GError **error)
{
	EVP_PKEY_CTX *rsa = NULL;
	EVP_MD_CTX *md = NULL;
	unsigned char *sig;
	EVP_PKEY *key;
	gboolean ok;
	size_t len;
	BIO *bio;

	if (!valid_pem (pem)) {
		invalid_key (error);
		return NULL;
	}

	bio = BIO_new_mem_buf (g_bytes_get_data (pem, NULL), (int) g_bytes_get_size (pem));
	key = bio ? PEM_read_bio_PrivateKey (bio, NULL, no_password, NULL) : NULL;
	BIO_free (bio);

	if (!valid_key (ed25519, key)) {
		EVP_PKEY_free (key);
		invalid_key (error);
		return NULL;
	}

	len = EVP_PKEY_size (key);
	sig = g_malloc (len);

	/* RFC 8463 signs the 32 digest octets using one-shot pure Ed25519.
	 * For RSA use the prehashed API, not EVP_DigestSign (double hash). */
	if (ed25519) {
		md = EVP_MD_CTX_new ();
		ok = md && EVP_DigestSignInit (md, NULL, NULL, NULL, key) > 0 &&
			EVP_DigestSign (md, sig, &len, digest, 32) > 0;
	} else {
		rsa = rsa_context (key, TRUE);
		ok = rsa && EVP_PKEY_sign (rsa, sig, &len, digest, 32) > 0;
	}

	EVP_MD_CTX_free (md);
	EVP_PKEY_CTX_free (rsa);
	EVP_PKEY_free (key);

	if (ok)
		return g_bytes_new_take (sig, len);

	g_free (sig);
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "DKIM signing failed");

	return NULL;
}

static GMimeDkimPublicKey *
public_key_import (gboolean ed25519, GBytes *bytes, gboolean *weak_key, GError **error)
{
	GMimeDkimPublicKey *result;
	const guint8 *seq, *data;
	gsize len, size;
	EVP_PKEY *key = NULL;

	data = g_bytes_get_data (bytes, &size);

	if (ed25519) {
		if (size == 32)
			key = EVP_PKEY_new_raw_public_key (EVP_PKEY_ED25519, NULL, data, size);
	} else if (rsa_sequence (bytes, &seq, &len)) {
		/* Accept both RFC 6376's RSAPublicKey and the SubjectPublicKeyInfo
		 * used in practice (including RFC 8463 Appendix A). */
		const guint8 *p = data;

		key = *seq == 0x02 ? d2i_PublicKey (EVP_PKEY_RSA, NULL, &p, size) : d2i_PUBKEY (NULL, &p, size);

		if (p != data + size) {
			EVP_PKEY_free (key);
			key = NULL;
		}
	}

	if (!valid_key (ed25519, key)) {
		if (weak_key)
			*weak_key = !ed25519 && key && EVP_PKEY_base_id (key) == EVP_PKEY_RSA &&
				EVP_PKEY_bits (key) > 0 && EVP_PKEY_bits (key) < 1024;
		EVP_PKEY_free (key);
		invalid_key (error);
		return NULL;
	}

	result = public_key_new (ed25519, bytes);
	result->native = key;

	return result;
}

gboolean
_g_mime_dkim_verify_digest_full (gboolean ed25519, GBytes *bytes, const guint8 digest[32],
				 GBytes *signature, gboolean *weak_key, GError **error)
{
	GMimeDkimPublicKey *key;
	const guint8 *sig;
	gsize slen;
	int ret = -1;

	if (!(key = _g_mime_dkim_public_key_get (ed25519, bytes, weak_key, error)))
		return FALSE;

	g_mutex_lock (&key->mutex);
	sig = g_bytes_get_data (signature, &slen);

	if (slen != (gsize) EVP_PKEY_size (key->native)) {
		ret = 0;
	} else if (ed25519) {
		EVP_MD_CTX *md = EVP_MD_CTX_new ();

		if (md && EVP_DigestVerifyInit_ex (md, NULL, NULL, NULL, NULL, key->native, NULL) > 0)
			ret = EVP_DigestVerify (md, sig, slen, digest, 32);

		EVP_MD_CTX_free (md);
	} else {
		EVP_PKEY_CTX *rsa = rsa_context (key->native, FALSE);

		if (rsa)
			ret = EVP_PKEY_verify (rsa, sig, slen, digest, 32);

		EVP_PKEY_CTX_free (rsa);
	}

	g_mutex_unlock (&key->mutex);
	_g_mime_dkim_public_key_unref (key);

	if (ret < 0)
		g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "DKIM verification failed");

	return ret == 1;
}

#else

GMimeDkimPublicKey *
_g_mime_dkim_public_key_get (gboolean ed25519, GBytes *bytes, gboolean *weak_key, GError **error)
{
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "DKIM crypto support is disabled");
	return NULL;
}

GBytes *
_g_mime_dkim_sign_digest (gboolean ed25519, GBytes *pem, const guint8 digest[32], GError **error)
{
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "DKIM crypto support is disabled");
	return NULL;
}

gboolean
_g_mime_dkim_verify_digest_full (gboolean ed25519, GBytes *key, const guint8 digest[32],
				 GBytes *signature, gboolean *weak_key, GError **error)
{
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "DKIM crypto support is disabled");
	return FALSE;
}

#endif

gboolean
_g_mime_dkim_verify_digest (gboolean ed25519, GBytes *key, const guint8 digest[32], GBytes *signature, GError **error)
{
	return _g_mime_dkim_verify_digest_full (ed25519, key, digest, signature, NULL, error);
}
