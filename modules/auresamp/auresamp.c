/**
 * @file auresamp.c  A filter module that inserts a resampler into the audio
 *                   pipeline if needed
 *
 * Copyright (C) 2022 Commend.com - c.spielberger@commend.com
 */

#include <re.h>
#include <rem.h>
#include <baresip.h>


/**
 *  The auresamp module is one of the audio filters. The order of the filters
 *  is specified by the order in the config file.
 *
 *  .    .--------.   .-------.   .----------.   .--------.
 *  |    |        |   |       |   | filters  |   |        |
 *  |O-->| ausrc  |-->| aubuf |-->|   e.g.   |-->| encode |--> RTP
 *  |    |        |   |       |   | auresamp |   |        |
 *  '    '---- ---'   '-------'   '----------'   '--------'
 *
 *       .--------.   .-------.   .----------.   .--------.
 * |\    |        |   |       |   | filters  |   |        |
 * | |<--| auplay |<--| aubuf |<--|   e.g.   |<--| decode |<-- RTP
 * |/    |        |   |       |   | auresamp |   |        |
 *       '--------'   '-------'   '----------'   '--------'
 */

struct auresamp_st {
	union {
		struct aufilt_enc_st eaf;
		struct aufilt_dec_st daf;
	} u;                     /* inheritance                              */

	int16_t *sampv;          /* audio format conversion buffer           */
	size_t sampsz;           /* size of sampv buffer                     */
	int16_t *rsampv;         /* resampled data                           */
	size_t rsampsz;          /* size of rsampv buffer                    */
	struct auresamp resamp;  /* resampler                                */
	struct aufilt_prm oprm;  /* filter output parameters                 */
	const char *dbg;         /* debugging "encoder"/"decoder"            */
};


static void common_destructor(void *arg)
{
	struct auresamp_st *st = arg;

	mem_deref(st->rsampv);
	mem_deref(st->sampv);
}


static void enc_destructor(void *arg)
{
	struct auresamp_st *st = arg;

	list_unlink(&st->u.eaf.le);
	common_destructor(st);
}


static void dec_destructor(void *arg)
{
	struct auresamp_st *st = arg;

	list_unlink(&st->u.daf.le);
	common_destructor(st);
}


static int sampv_check_size(struct auresamp_st *st, size_t size)
{
	if (st->sampsz >= size)
		return 0;

	st->sampsz = 0;
	st->sampv = mem_deref(st->sampv);
	st->sampv = mem_zalloc(size, NULL);
	if (!st->sampv)
		return ENOMEM;

	st->sampsz = size;
	return 0;
}


static int rsampv_check_size(struct auresamp_st *st, struct auframe *af)
{
	size_t in_denom = (size_t)af->srate * af->ch;
	size_t out_sampc;
	size_t psize;

	out_sampc = (af->sampc * st->oprm.srate * st->oprm.ch + in_denom - 1) /
		    in_denom;
	psize = out_sampc * sizeof(int16_t);

	/* auresamp minimum output size is the input size */
	psize = max(psize, af->sampc * sizeof(int16_t));
	if (st->rsampsz < psize) {
		st->rsampsz = 0;
		st->rsampv = mem_deref(st->rsampv);
		st->rsampv = mem_zalloc(psize, NULL);
		if (!st->rsampv)
			return ENOMEM;

		st->rsampsz = psize;
	}

	return 0;
}


static int resamp_setup(struct auresamp_st *st, struct auframe *af)
{
	int err = 0;

	err = auresamp_setup(&st->resamp, af->srate, af->ch,
			     st->oprm.srate, st->oprm.ch);
	if (err) {
		warning("resample: auresamp_setup error (%m)\n", err);
		return err;
	}

	return rsampv_check_size(st, af);
}


static int common_update(struct auresamp_st **stp, struct aufilt_prm *oprm,
			 mem_destroy_h *dh)
{
	struct auresamp_st *st;
	if (!stp || !oprm)
		return EINVAL;

	if (!oprm->ch || !oprm->srate)
		return EINVAL;

	if (*stp)
		return 0;

	st = mem_zalloc(sizeof(*st), dh);
	if (!st)
		return ENOMEM;

	st->oprm = *oprm;
	auresamp_init(&st->resamp);

	*stp = st;
	return 0;
}


static int common_resample(struct auresamp_st *st, struct auframe *af)
{
	size_t rsampc;
	int16_t *sampv;
	int err = 0;

	if (st->dbg) {
		debug("auresamp: resample %s %u/%u (%s) --> %u/%u (%s)\n",
		      st->dbg, af->srate, af->ch, aufmt_name(af->fmt),
		      st->oprm.srate, st->oprm.ch, aufmt_name(st->oprm.fmt));
		st->dbg = NULL;
	}

	if (!af->ch || !af->srate)
		return EINVAL;

	if (st->oprm.srate == af->srate && st->oprm.ch == af->ch) {
		st->rsampsz = 0;
		st->sampsz = 0;
		st->rsampv = mem_deref(st->rsampv);
		st->sampv  = mem_deref(st->sampv);
		return 0;
	}

	sampv = af->sampv;
	if (af->fmt != AUFMT_S16LE) {
		err = sampv_check_size(st, af->sampc * sizeof(int16_t));
		if (err)
			return err;

		auconv_to_s16(st->sampv, af->fmt, af->sampv, af->sampc);
		sampv = st->sampv;
	}

	if (st->resamp.irate != af->srate || st->resamp.ich != af->ch)
		err = resamp_setup(st, af);
	else
		err = rsampv_check_size(st, af);

	if (err)
		return err;

	rsampc = st->rsampsz / sizeof(int16_t);
	err = auresamp(&st->resamp, st->rsampv, &rsampc, sampv, af->sampc);
	if (err) {
		warning("resample: auresamp error (%m)\n", err);
		return err;
	}

	if (st->oprm.fmt != AUFMT_S16LE) {
		err = sampv_check_size(st, rsampc *
				       aufmt_sample_size(st->oprm.fmt));
		if (err)
			return err;

		auconv_from_s16(st->oprm.fmt, st->sampv, st->rsampv, rsampc);
		af->sampv = st->sampv;
	}
	else {
		af->sampv = st->rsampv;
	}

	af->sampc = rsampc;
	af->fmt   = st->oprm.fmt;
	af->srate = st->oprm.srate;
	af->ch    = st->oprm.ch;

	return err;
}


static int encode_update(struct aufilt_enc_st **stp, void **ctx,
			 const struct aufilt *af, struct aufilt_prm *oprm,
			 const struct audio *au)
{
	struct auresamp_st **cstp = (struct auresamp_st **) stp;
	int err;
	(void)af;
	(void)ctx;
	(void)au;

	err = common_update(cstp, oprm, enc_destructor);
	if (err)
		return err;

	(*cstp)->dbg = "encoder";
	return 0;
}


static int decode_update(struct aufilt_dec_st **stp, void **ctx,
			 const struct aufilt *af, struct aufilt_prm *oprm,
			 const struct audio *au)
{
	struct auresamp_st **cstp = (struct auresamp_st **) stp;
	int err;
	(void)af;
	(void)ctx;
	(void)au;

	err = common_update(cstp, oprm, dec_destructor);
	if (err)
		return err;

	(*cstp)->dbg = "decoder";
	return 0;
}


static int encode(struct aufilt_enc_st *aufilt_enc_st, struct auframe *af)
{
	struct auresamp_st *st = (struct auresamp_st *) aufilt_enc_st;

	if (!st || !af)
		return EINVAL;

	return common_resample(st, af);
}


static int decode(struct aufilt_dec_st *aufilt_dec_st, struct auframe *af)
{
	struct auresamp_st *st = (struct auresamp_st *) aufilt_dec_st;

	if (!st || !af)
		return EINVAL;

	return common_resample(st, af);
}


static struct aufilt resample = {.name	  = "auresamp",
				 .encupdh = encode_update,
				 .ench	  = encode,
				 .decupdh = decode_update,
				 .dech	  = decode};


static int module_init(void)
{
	aufilt_register(baresip_aufiltl(), &resample);

	return 0;
}


static int module_close(void)
{
	aufilt_unregister(&resample);
	return 0;
}


EXPORT_SYM const struct mod_export DECL_EXPORTS(auresamp) = {
	"auresamp",
	"filter",
	module_init,
	module_close
};
