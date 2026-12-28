/*-------------------------------------------------------------------------
 *
 * multirangetypes_mest.c
 *    Multi-Entry GiST and Multi-Entry SP-GiST support for multirange types.
 *
 * Both operator classes index each range of a multirange as an entry of its
 * own, or, with the option max_ranges, at most that many ranges, each covering
 * several consecutive ranges of the multirange. The index then has the
 * structure of a range_ops index, so the functions below translate a query on
 * multiranges into one on ranges, and leave the rest to the functions of
 * range_ops.
 *
 * A query on a multirange M is tested on one of its entries E at a time, and
 * must succeed for at least one E whenever M matches. Applying the operator of
 * the query to E achieves that for most operators:
 *
 *  M << Q, M &< Q, M &> Q, M >> Q, M <@ Q: every E satisfies E op Q.
 *  M && Q, M @> elem, M @> r: some E satisfies E op Q. The ranges of M are
 *    separated by gaps, so a range r contained in M is contained in one of
 *    them.
 *  M -|- Q: the first or the last E satisfies E -|- Q.
 *
 * The exceptions are:
 *
 *  M @> Q, Q a multirange: some E contains the first range of Q.
 *  M = Q: the first E is equal to the first entry that Q would have.
 *  M <@ Q, Q a multirange, with max_ranges: E may cover gaps of M that are not
 *    in Q, but it is contained in the range that covers Q.
 *
 * In general the other ranges of M must be checked too, so the result needs a
 * recheck; me_exact() says when it doesn't.
 *
 * Portions Copyright (c) 1996-2026, PostgreSQL Global Development Group
 * Portions Copyright (c) 1994, Regents of the University of California
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"

#include "access/gist.h"
#include "access/reloptions.h"
#include "access/spgist.h"
#include "access/stratnum.h"
#include "catalog/pg_type.h"
#include "utils/array.h"
#include "utils/fmgrprotos.h"
#include "utils/lsyscache.h"
#include "utils/multirangetypes.h"
#include "utils/rangetypes.h"

/* Values of the option max_ranges; the default is to keep all the ranges */
#define MEST_MULTIRANGE_MAX_RANGES_DEFAULT    -1
#define MEST_MULTIRANGE_MAX_RANGES_MAX        10000
#define MEST_MULTIRANGE_MAX_RANGES()   (PG_HAS_OPCLASS_OPTIONS() ? \
          ((MestMultirangeOptions *) PG_GET_OPCLASS_OPTIONS())->max_ranges : \
          MEST_MULTIRANGE_MAX_RANGES_DEFAULT)

/* Options of the operator classes */
typedef struct
{
  int32   vl_len_;      /* varlena header (do not touch directly!) */
  int     max_ranges;   /* maximum number of entries, no maximum if < 1 */
} MestMultirangeOptions;

/*****************************************************************************
 * Splitting a multirange into ranges
 *****************************************************************************/

/*
 * Number of ranges that represent a non-empty multirange, given the maximum
 */
static int
me_range_count(const MultirangeType *mr, int max_ranges)
{
  if (max_ranges < 1 || mr->rangeCount <= max_ranges)
    return mr->rangeCount;
  return max_ranges;
}

/*
 * Return the i-th of the 'count' ranges that represent a non-empty multirange
 *
 * Each covers the same number of consecutive ranges of the multirange, except
 * that the first ones cover one more if the division leaves a remainder.
 */
static RangeType *
me_get_range(TypeCacheEntry *rangetyp, const MultirangeType *mr, int count,
  int i)
{
  int size = mr->rangeCount / count;
  int remainder = mr->rangeCount % count;
  int first = i * size + Min(i, remainder);
  int last = first + size - (i < remainder ? 0 : 1);
  RangeBound lower, upper, tmp;

  multirange_get_bounds(rangetyp, mr, first, &lower, &tmp);
  multirange_get_bounds(rangetyp, mr, last, &tmp, &upper);
  return make_range(rangetyp, &lower, &upper, false, NULL);
}

static TypeCacheEntry *
me_range_typcache(const MultirangeType *mr)
{
  return lookup_type_cache(MultirangeTypeGetOid(mr),
    TYPECACHE_MULTIRANGE_INFO)->rngtype;
}

PG_FUNCTION_INFO_V1(multirange_ranges);
/*
 * Return the ranges of a multirange, merging consecutive ones if needed to
 * have at most as many as the last argument, if that is positive
 */
Datum
multirange_ranges(PG_FUNCTION_ARGS)
{
  MultirangeType *mr = PG_GETARG_MULTIRANGE_P(0);
  int32 max_ranges = PG_GETARG_INT32(1);
  TypeCacheEntry *rangetyp = me_range_typcache(mr);
  Datum *ranges;
  int count;

  if (MultirangeIsEmpty(mr))
    PG_RETURN_NULL();

  count = me_range_count(mr, max_ranges);
  ranges = palloc_array(Datum, count);
  for (int i = 0; i < count; i++)
    ranges[i] = RangeTypePGetDatum(me_get_range(rangetyp, mr, count, i));
  PG_RETURN_ARRAYTYPE_P(construct_array(ranges, count, rangetyp->type_id,
    rangetyp->typlen, rangetyp->typbyval, rangetyp->typalign));
}

/*****************************************************************************
 * Support functions of both operator classes
 *****************************************************************************/

PG_FUNCTION_INFO_V1(multirange_mest_options);
/*
 * Options of the operator classes
 */
Datum
multirange_mest_options(PG_FUNCTION_ARGS)
{
  local_relopts *relopts = (local_relopts *) PG_GETARG_POINTER(0);

  init_local_reloptions(relopts, sizeof(MestMultirangeOptions));
  add_local_int_reloption(relopts, "max_ranges",
              "maximum number of ranges for extract method",
              MEST_MULTIRANGE_MAX_RANGES_DEFAULT, 1,
              MEST_MULTIRANGE_MAX_RANGES_MAX,
              offsetof(MestMultirangeOptions, max_ranges));

  PG_RETURN_VOID();
}

PG_FUNCTION_INFO_V1(multirange_mest_extract);
/*
 * extractValue: the empty multirange becomes a single empty range, as it needs
 * an index entry too
 */
Datum
multirange_mest_extract(PG_FUNCTION_ARGS)
{
  MultirangeType *mr = PG_GETARG_MULTIRANGE_P(0);
  int32 *nentries = (int32 *) PG_GETARG_POINTER(1);
  TypeCacheEntry *rangetyp = me_range_typcache(mr);
  Datum *entries;

  if (MultirangeIsEmpty(mr))
  {
    *nentries = 1;
    entries = palloc_object(Datum);
    entries[0] = RangeTypePGetDatum(make_empty_range(rangetyp));
  }
  else
  {
    *nentries = me_range_count(mr, MEST_MULTIRANGE_MAX_RANGES());
    entries = palloc_array(Datum, *nentries);
    for (int i = 0; i < *nentries; i++)
      entries[i] = RangeTypePGetDatum(me_get_range(rangetyp, mr, *nentries, i));
  }
  PG_RETURN_POINTER(entries);
}

/*
 * Return a range Q' such that, for a multirange M that satisfies M op Q, one
 * of its entries E satisfies E op Q', where op is the operator of 'strategy'
 *
 * For @> it is the first range of Q, and for = its first entry. For the other
 * operators it is the range that covers Q. For <<, &<, &>, >> and -|-, E op Q'
 * is then the same test as E op Q; for && and <@ it is a looser one.
 */
static RangeType *
me_query_range(StrategyNumber strategy, const MultirangeType *query,
  int max_ranges)
{
  TypeCacheEntry *rangetyp = me_range_typcache(query);
  int count = 1;

  if (MultirangeIsEmpty(query))
    return make_empty_range(rangetyp);
  if (strategy == RANGESTRAT_CONTAINS)
    count = query->rangeCount;
  else if (strategy == RANGESTRAT_EQ)
    count = me_range_count(query, max_ranges);
  return me_get_range(rangetyp, query, count, 0);
}

/*
 * Does an entry E of a multirange M satisfying E op Q prove that M op Q?
 */
static bool
me_exact(StrategyNumber strategy, Oid subtype, Datum query, int max_ranges)
{
  /* E may cover gaps of M */
  if (max_ranges >= 1)
    return false;

  switch (strategy)
  {
    case RANGESTRAT_OVERLAPS:
    case RANGESTRAT_CONTAINS_ELEM:
      return true;
    case RANGESTRAT_CONTAINS:
      /* when Q has one range, E @> Q' is E @> Q */
      return subtype == ANYRANGEOID ||
        DatumGetMultirangeTypeP(query)->rangeCount <= 1;
    default:
      return false;
  }
}

/*****************************************************************************
 * Multi-Entry GiST
 *****************************************************************************/

PG_FUNCTION_INFO_V1(multirange_mgist_consistent);
/*
 * GiST consistent function: that of range_ops on the translated query
 */
Datum
multirange_mgist_consistent(PG_FUNCTION_ARGS)
{
  Datum   query = PG_GETARG_DATUM(1);
  StrategyNumber strategy = (StrategyNumber) PG_GETARG_UINT16(2);
  Oid     subtype = PG_GETARG_OID(3);
  bool   *recheck = (bool *) PG_GETARG_POINTER(4);
  int     max_ranges = MEST_MULTIRANGE_MAX_RANGES();
  bool    exact;
  Datum   result;
  LOCAL_FCINFO(rangefcinfo, 5);

  /* Invalid subtype means that query type matches the indexed type */
  if (!OidIsValid(subtype))
    subtype = ANYMULTIRANGEOID;

  exact = me_exact(strategy, subtype, query, max_ranges);

  if (subtype == ANYMULTIRANGEOID &&
    (strategy == RANGESTRAT_CONTAINS || strategy == RANGESTRAT_EQ ||
     (strategy == RANGESTRAT_CONTAINED_BY && max_ranges >= 1)))
  {
    query = RangeTypePGetDatum(me_query_range(strategy,
      DatumGetMultirangeTypeP(query), max_ranges));
    subtype = ANYRANGEOID;
  }

  InitFunctionCallInfoData(*rangefcinfo, fcinfo->flinfo, 5,
    fcinfo->fncollation, NULL, NULL);
  memcpy(rangefcinfo->args, fcinfo->args, 5 * sizeof(NullableDatum));
  rangefcinfo->args[1].value = query;
  rangefcinfo->args[3].value = ObjectIdGetDatum(subtype);
  result = range_gist_consistent(rangefcinfo);

  *recheck = !exact;
  return result;
}

/*****************************************************************************
 * Multi-Entry SP-GiST
 *****************************************************************************/

/* The type of a scan key's query, which is the indexed type if unspecified */
static Oid
me_query_type(ScanKey key)
{
  return OidIsValid(key->sk_subtype) ? key->sk_subtype : ANYMULTIRANGEOID;
}

/*
 * Make 'rangekey' a copy of scan key 'key', with a multirange query replaced
 * by the range query that me_query_range() makes of it
 */
static void
me_range_scankey(ScanKey key, ScanKey rangekey, int max_ranges)
{
  *rangekey = *key;
  if (me_query_type(key) == ANYMULTIRANGEOID)
  {
    rangekey->sk_argument = RangeTypePGetDatum(me_query_range(key->sk_strategy,
      DatumGetMultirangeTypeP(key->sk_argument), max_ranges));
    rangekey->sk_subtype = ANYRANGEOID;
  }
}

/*
 * Call SP-GiST support function 'fn' of range_ops with arguments 'in' and
 * 'out'. It shares the FmgrInfo of the caller, where both cache the entry of
 * the range type.
 */
static Datum
call_range_ops(PGFunction fn, FunctionCallInfo fcinfo, void *in, void *out)
{
  LOCAL_FCINFO(rangefcinfo, 2);

  InitFunctionCallInfoData(*rangefcinfo, fcinfo->flinfo, 2,
    fcinfo->fncollation, NULL, NULL);
  rangefcinfo->args[0].value = PointerGetDatum(in);
  rangefcinfo->args[0].isnull = false;
  rangefcinfo->args[1].value = PointerGetDatum(out);
  rangefcinfo->args[1].isnull = false;
  return fn(rangefcinfo);
}

PG_FUNCTION_INFO_V1(mspg_multirange_config);
/*
 * SP-GiST config function: as for range_ops, except that the leaves hold
 * ranges of the multirange, which index-only scans can't return
 */
Datum
mspg_multirange_config(PG_FUNCTION_ARGS)
{
  spgConfigIn *cfgin = (spgConfigIn *) PG_GETARG_POINTER(0);
  spgConfigOut *cfg = (spgConfigOut *) PG_GETARG_POINTER(1);

  cfg->prefixType = ANYRANGEOID;
  cfg->labelType = VOIDOID; /* we don't need node labels */
  cfg->leafType = get_multirange_range(cfgin->attType);
  cfg->canReturnData = false;
  cfg->longValuesOK = false;
  PG_RETURN_VOID();
}

PG_FUNCTION_INFO_V1(mspg_multirange_quad_inner_consistent);
/*
 * SP-GiST inner consistent function
 *
 * An entry E overlaps a multirange Q exactly when it overlaps one of the
 * ranges of Q. If E covers no gaps, the same holds for being contained. So
 * when the only scan key is one of these with a multirange of several ranges,
 * we visit the nodes that range_ops would visit for one of its ranges, which
 * is tighter than for the range that covers Q. (A multi-entry index scan has
 * at most one key.)
 *
 * range_ops decides which nodes to visit from the centroid of the current
 * inner tuple only, relying on the inner tuples above to have excluded the
 * rest, so each range of Q must only be tested in the subtrees that it led to.
 * We pass the ranges that led to a node down to it as its traversal value, an
 * array of flags. (range_ops doesn't use traversal values for these
 * operators.)
 */
Datum
mspg_multirange_quad_inner_consistent(PG_FUNCTION_ARGS)
{
  spgInnerConsistentIn *in = (spgInnerConsistentIn *) PG_GETARG_POINTER(0);
  spgInnerConsistentOut *out = (spgInnerConsistentOut *) PG_GETARG_POINTER(1);
  spgInnerConsistentIn rangein = *in;
  ScanKey key = &in->scankeys[0];
  int max_ranges = MEST_MULTIRANGE_MAX_RANGES();

  if (in->nkeys == 1 &&
    me_query_type(key) == ANYMULTIRANGEOID &&
    (key->sk_strategy == RANGESTRAT_OVERLAPS ||
     (key->sk_strategy == RANGESTRAT_CONTAINED_BY && max_ranges < 1)) &&
    DatumGetMultirangeTypeP(key->sk_argument)->rangeCount > 1)
  {
    MultirangeType *query = DatumGetMultirangeTypeP(key->sk_argument);
    TypeCacheEntry *rangetyp = me_range_typcache(query);
    bool *ranges = in->traversalValue;  /* NULL at the root */
    bool **noderanges = palloc0_array(bool *, in->nNodes);
    ScanKeyData rangekey = *key;

    rangein.scankeys = &rangekey;
    rangekey.sk_subtype = ANYRANGEOID;
    for (int i = 0; i < query->rangeCount; i++)
    {
      spgInnerConsistentOut rangeout = {0};

      if (ranges != NULL && !ranges[i])
        continue;
      rangekey.sk_argument =
        RangeTypePGetDatum(multirange_get_range(rangetyp, query, i));
      call_range_ops(spg_range_quad_inner_consistent, fcinfo, &rangein,
        &rangeout);
      for (int j = 0; j < rangeout.nNodes; j++)
      {
        int node = rangeout.nodeNumbers[j];

        if (noderanges[node] == NULL)
          noderanges[node] = MemoryContextAllocZero(in->traversalMemoryContext,
            query->rangeCount);
        noderanges[node][i] = true;
      }
    }

    out->nodeNumbers = palloc_array(int, in->nNodes);
    out->traversalValues = palloc_array(void *, in->nNodes);
    out->nNodes = 0;
    for (int node = 0; node < in->nNodes; node++)
    {
      if (noderanges[node] == NULL)
        continue;
      out->nodeNumbers[out->nNodes] = node;
      out->traversalValues[out->nNodes] = noderanges[node];
      out->nNodes++;
    }
    PG_RETURN_VOID();
  }

  rangein.scankeys = palloc_array(ScanKeyData, in->nkeys);
  for (int i = 0; i < in->nkeys; i++)
    me_range_scankey(&in->scankeys[i], &rangein.scankeys[i], max_ranges);

  return call_range_ops(spg_range_quad_inner_consistent, fcinfo, &rangein, out);
}

PG_FUNCTION_INFO_V1(mspg_multirange_quad_leaf_consistent);
/*
 * SP-GiST leaf consistent function
 *
 * The range query that me_query_range() makes of && and <@ with a multirange
 * is looser than the original one, so these are tested here where possible.
 * The other scan keys are left to range_ops.
 */
Datum
mspg_multirange_quad_leaf_consistent(PG_FUNCTION_ARGS)
{
  spgLeafConsistentIn *in = (spgLeafConsistentIn *) PG_GETARG_POINTER(0);
  spgLeafConsistentOut *out = (spgLeafConsistentOut *) PG_GETARG_POINTER(1);
  RangeType *entry = DatumGetRangeTypeP(in->leafDatum);
  TypeCacheEntry *typcache = range_get_typcache(fcinfo, RangeTypeGetOid(entry));
  spgLeafConsistentIn rangein = *in;
  int max_ranges = MEST_MULTIRANGE_MAX_RANGES();
  bool recheck = false;

  rangein.scankeys = palloc_array(ScanKeyData, in->nkeys);
  rangein.nkeys = 0;
  for (int i = 0; i < in->nkeys; i++)
  {
    ScanKey key = &in->scankeys[i];
    StrategyNumber strategy = key->sk_strategy;
    Oid subtype = me_query_type(key);

    if (!me_exact(strategy, subtype, key->sk_argument, max_ranges))
      recheck = true;

    if (subtype == ANYMULTIRANGEOID && strategy == RANGESTRAT_OVERLAPS)
    {
      if (!range_overlaps_multirange_internal(typcache, entry,
          DatumGetMultirangeTypeP(key->sk_argument)))
        PG_RETURN_BOOL(false);
    }
    else if (subtype == ANYMULTIRANGEOID &&
      strategy == RANGESTRAT_CONTAINED_BY && max_ranges < 1)
    {
      if (!multirange_contains_range_internal(typcache,
          DatumGetMultirangeTypeP(key->sk_argument), entry))
        PG_RETURN_BOOL(false);
    }
    else
      me_range_scankey(key, &rangein.scankeys[rangein.nkeys++], max_ranges);
  }

  if (!DatumGetBool(call_range_ops(spg_range_quad_leaf_consistent, fcinfo,
      &rangein, out)))
    PG_RETURN_BOOL(false);

  out->recheck = recheck;
  PG_RETURN_BOOL(true);
}
