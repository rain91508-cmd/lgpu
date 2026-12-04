# LGPU CTS baselines.
#
# Two families of files live here:
#
#   mesa-lvp-fails.txt / mesa-lvp-skips.txt / mesa-lvp-flakes.txt
#       Verbatim copies of Mesa 26.3.1's Lavapipe curation (from the
#       fork: src/gallium/frontends/lavapipe/ci/lvp-{fails,skips,
#       flakes}.txt). They are PRIOR EXPECTATIONS for the reference
#       arm, not LGPU-owned state: never edit them here. When the
#       fork's curation is refreshed, re-copy and commit the update
#       as what it is — a Mesa curation import.
#
#   lgpu-*.txt and strict-groups.txt
#       LGPU-owned baselines, recorded from this suite's own runs
#       (the diff/ledger artifacts of a run are the source; see
#       ../README.md). Formats are deqp-runner's, extended where
#       noted:
#
#       lgpu-ref-fails.txt    case,Verdict — reference-arm results
#                             that override the Mesa prior (e.g. a
#                             case that fails on our build for a
#                             recorded, understood reason). Checked
#                             before mesa-lvp-fails.txt.
#       lgpu-sim-diverged.txt case,RefVerdict,SimVerdict — recorded
#                             sim-vs-reference divergences. Any
#                             divergence not listed here (in either
#                             direction) is unexpected.
#       lgpu-declines.txt     case,N — expected per-case decline
#                             counts in the sim arm. Cases not
#                             listed are expected to have zero.
#       lgpu-skips.txt        regexes, LGPU-owned curation skips
#                             (applied with mesa-lvp-skips.txt).
#       strict-groups.txt     group prefixes at zero declines. A
#                             group enters this list when its
#                             decline count reaches zero (user
#                             ruling, 2026-12-04: count now, strict
#                             per-group as groups reach zero); any
#                             later decline in a strict group fails
#                             the run.
#
# Seeding state (Phase 1, first run): the lgpu-* files start empty.
# The first CI run's reference arm is therefore checked against the
# Mesa priors (green-by-expectation), while sim divergences and
# decline counts surface in the run's aggregated ledger as the
# first true differential — they become baselines only by being
# recorded here, deliberately, after review.
