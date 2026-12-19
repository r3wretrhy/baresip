/**
 * @file test/presence.c  Baresip selftest -- presence
 *
 * Copyright (C) 2026 Zhaoqi Xu
 */
#include <string.h>
#include <re.h>
#include <baresip.h>
#include "test.h"
#include "sip/sipsrv.h"


struct pubtest {
	struct sip_server *srv;
	struct tmr tmr;
	int err;
	bool loaded;
};


static void publish_quit_handler(void *arg)
{
	struct pubtest *pt = arg;
	int err;

	if (!pt->srv->n_publish_req) {
		tmr_start(&pt->tmr, 20, publish_quit_handler, pt);
		return;
	}

	/* Same path as /quit while PUBLISH has not been answered. */
	ua_stop_all(false);

	if (!pt->srv->publish_msg)
		return;

	err = sip_replyf(pt->srv->sip, pt->srv->publish_msg, 200, "OK",
			 "SIP-ETag: t\r\n"
			 "Content-Length: 0\r\n"
			 "\r\n");
	pt->srv->publish_msg = mem_deref(pt->srv->publish_msg);
	if (err) {
		pt->err = err;
		re_cancel();
	}
}


int test_presence_publish_quit(void)
{
	struct pubtest pt;
	struct ua *ua = NULL;
	char aor[256];
	char buf[512];
	int err;

	memset(&pt, 0, sizeof(pt));
	tmr_init(&pt.tmr);

	err = ua_init("test", true, true, false);
	TEST_ERR(err);

	err = sip_server_alloc(&pt.srv, NULL, NULL);
	if (err) {
		warning("presence: sip server (%m)\n", err);
		goto out;
	}

	pt.srv->suspend_publish = true;

	err = sip_server_uri(pt.srv, aor, sizeof(aor), SIP_TRANSP_UDP);
	TEST_ERR(err);

	if (re_snprintf(buf, sizeof(buf),
			"%s;regint=0;pubint=60", aor) < 0) {
		err = ENOMEM;
		goto out;
	}

	err = ua_alloc(&ua, buf);
	TEST_ERR(err);

	ASSERT_EQ(60, (int)account_pubint(ua_account(ua)));

	err = module_load(".", "presence");
	TEST_ERR(err);
	pt.loaded = true;

	tmr_start(&pt.tmr, 20, publish_quit_handler, &pt);

	err = re_main_timeout(5000);
	if (err)
		goto out;

	if (pt.err) {
		err = pt.err;
		goto out;
	}

	ASSERT_TRUE(pt.srv->n_publish_req > 0);

 out:
	tmr_cancel(&pt.tmr);
	pt.srv = mem_deref(pt.srv);

	if (uag_sip()) {
		ua_stop_all(true);
		ua_close();
	}

	if (pt.loaded)
		module_unload("presence");

	contacts_enable_presence(baresip_contacts(), false);

	return err;
}
