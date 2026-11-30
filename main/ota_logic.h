#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Compare two semantic version strings (optional leading 'v', e.g. "v1.2.3" vs "1.2.0").
 * Returns <0 if a < b, 0 if equal, >0 if a > b.
 */
int ota_compare_semver(const char *a, const char *b);

/**
 * Normalize a version string by stripping any leading 'v'/'V' and whitespace.
 */
void ota_normalize_version(const char *in, char *out, size_t out_len);

/**
 * Extract release version (from "tag_name") and firmware binary URL
 * (from "browser_download_url" ending with ".bin", preferring "tempo-glow.bin")
 * from a GitHub Releases API JSON payload.
 *
 * Returns true if both version and download URL were found.
 */
bool ota_parse_github_release(const char *json,
                              char *out_version,
                              size_t out_version_len,
                              char *out_bin_url,
                              size_t out_bin_url_len);

#ifdef __cplusplus
}
#endif
