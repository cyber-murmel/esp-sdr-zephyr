/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The follow mode's decisions (follow.h).
 */

#include <string.h>

#include "follow.h"

void follow_init(struct follow *follow, uint32_t survey_ms, uint32_t channel_ms, uint32_t now_ms)
{
	memset(follow, 0, sizeof(*follow));
	follow->survey_ms = survey_ms;
	follow->channel_ms = channel_ms;
	follow->since = now_ms;
}

bool follow_sight(struct follow *follow, int channel, uint32_t points, bool from_survey,
		  uint32_t now_ms)
{
	unsigned int k = (unsigned int)(channel - FOLLOW_CHANNEL_FIRST);

	if (k >= FOLLOW_CHANNELS) {
		return false;
	}
	if (follow->channel != 0U) {
		if (!from_survey && channel == follow->channel) {
			follow->last = now_ms;
		}
		return false;
	}
	if (!from_survey) {
		return false;
	}
	follow->sights[k] = follow->sights[k] > UINT16_MAX - points ? UINT16_MAX
							  : (uint16_t)(follow->sights[k] + points);
	follow->newest = (uint8_t)channel;
	return follow->sights[k] >= FOLLOW_SIGHT_POINTS;
}

/*
 * The channel with the most points in this survey, the newest among equals, leaving out
 * @p except; 0: none has enough.
 */
static uint8_t busiest(const struct follow *follow, uint8_t except)
{
	uint16_t most = FOLLOW_SIGHT_POINTS - 1U;
	uint8_t channel = 0;

	for (unsigned int k = 0; k < FOLLOW_CHANNELS; k++) {
		if (FOLLOW_CHANNEL_FIRST + k != except && follow->sights[k] > most) {
			most = follow->sights[k];
			channel = (uint8_t)(FOLLOW_CHANNEL_FIRST + k);
		}
	}
	if (channel != 0U && follow->newest != except &&
	    follow->sights[follow->newest - FOLLOW_CHANNEL_FIRST] == most) {
		channel = follow->newest;
	}
	return channel;
}

enum follow_act follow_step(struct follow *follow, uint32_t now_ms, uint32_t *wait_ms)
{
	if (follow->channel == 0U) {
		uint32_t survey_elapsed_ms = now_ms - follow->since;
		uint8_t channel;

		if (survey_elapsed_ms < follow->survey_ms) {
			*wait_ms = follow->survey_ms - survey_elapsed_ms;
			return FOLLOW_STAY;
		}
		/* Others take turns with a busy channel: back to it only if nothing else showed. */
		channel = busiest(follow, follow->previous);
		if (channel == 0U) {
			channel = busiest(follow, 0U);
		}
		if (channel == 0U) {
			*wait_ms = FOLLOW_IDLE_MS;
			return FOLLOW_STAY;
		}
		follow->channel = channel;
		follow->since = now_ms;
		follow->last = now_ms;
		*wait_ms = follow->channel_ms;
		return FOLLOW_TO_CHANNEL;
	}

	uint32_t quiet = now_ms - follow->last, stay = now_ms - follow->since;
	uint32_t stay_max = FOLLOW_STAY_MAX * follow->channel_ms;

	if (quiet >= follow->channel_ms || stay >= stay_max) {
		follow->previous = follow->channel;
		follow->channel = 0U;
		follow->newest = 0U;
		follow->since = now_ms;
		memset(follow->sights, 0, sizeof(follow->sights));
		*wait_ms = follow->survey_ms;
		return FOLLOW_TO_SURVEY;
	}
	*wait_ms = follow->channel_ms - quiet < stay_max - stay ? follow->channel_ms - quiet
							   : stay_max - stay;
	return FOLLOW_STAY;
}
