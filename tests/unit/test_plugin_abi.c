/* SPDX-License-Identifier: MIT */
/*
 * test_plugin_abi.c — which plugins the loader takes for an ABI version.
 * INTP_PLUGIN_ABI_VERSION is 0 until 1.0, so no plugin can be too old for
 * it yet, and only a test can ask about other versions.
 */

#include "../../src/core/plugin_loader.h"
#include "intp_test.h"

int main(void)
{
	INTP_TEST_BEGIN("core/plugin-abi");

	/* Built for one version, as INTP_PLUGIN_DEFINE does by default. */
	INTP_EXPECT(intp_plugin_abi_fits(0, 0, 0));
	INTP_EXPECT(!intp_plugin_abi_fits(1, 1, 0));
	INTP_EXPECT(!intp_plugin_abi_fits(1, 1, 2));

	/* For a range of them. */
	INTP_EXPECT(!intp_plugin_abi_fits(2, 4, 1));
	INTP_EXPECT(intp_plugin_abi_fits(2, 4, 2));
	INTP_EXPECT(intp_plugin_abi_fits(2, 4, 4));
	INTP_EXPECT(!intp_plugin_abi_fits(2, 4, 5));

	/* The wrong way around. */
	INTP_EXPECT(!intp_plugin_abi_fits(4, 2, 3));

	return INTP_TEST_END();
}
