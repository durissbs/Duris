// account.h
//

#ifndef DURIS_ACCOUNT_H
#define DURIS_ACCOUNT_H

#include "account/racewar_admission.h"

#include <stddef.h>
#include <stdint.h>

#include <functional>

#ifndef _DE_
#include "core/structs.h"
#endif

/* Forward-declares struct descriptor_data.  Prototypes below spell the struct out
 * because core/structs.h includes this header before its descriptor typedef exists. */
#include "account/account_recovery.h"

#define USE_ACCOUNT

#define ACCT_IMMORTAL 0
#define ACCT_GOOD 1
#define ACCT_EVIL 2

/* Persisted before account deletion crosses its cancellation boundary. */
#define ACCOUNT_BLOCK_DELETION 2

#define MAX_CHARS_PER_ACCOUNT 16

struct acct_ip
{ // Account IP Information
	char *hostname;
	char *ip_address;
	unsigned long int count;
	time_t last_seen; // the last login from it; it is kept 30 days after (ADR 0003)
	struct acct_ip *next;
};

struct acct_chars
{ // Account Character Entry
	int pid;
	char *charname;
	unsigned long int count;
	long int last;
	char blocked;
	/* The racewar the account admits the character by (account_admission_racewar()). */
	char racewar;
	int level;
	int race;
	unsigned int m_class;
	unsigned int secondary_class;
	int spec;
	int last_room;
	long last_save;
	long played; /* seconds played, as of the last save */
	/* The character's own racewar (RACEWAR_*), as GET_RACEWAR() keys the bank; 0 when
	 * not yet known. */
	char player_racewar;
	struct acct_chars *next;
};

#ifndef _DE_
/* Immortals are exempt from racewar admission; everyone else is admitted as good or
 * evil. */
inline char account_admission_racewar(int player_racewar, bool immortal)
{
	return immortal ? ACCT_IMMORTAL : player_racewar == RACEWAR_EVIL ? ACCT_EVIL : ACCT_GOOD;
}
#endif

struct acct_entry
{ // Main Account Structure
	char *acct_name;
	char *acct_email;
	char *acct_password;
	char *acct_confirmation;

	int num_ips;
	int num_chars;

	struct acct_ip *acct_unique_ips;
	struct acct_chars *acct_character_list;

	char acct_blocked;
	char acct_confirmed;
	char acct_confirmation_sent;

	long int acct_last;
	long int acct_good;
	long int acct_evil;

	unsigned long int acct_flags1;
	unsigned long int acct_flags2;
	unsigned long int acct_flags3;
	unsigned long int acct_flags4;
	char acct_last_read_news_hash[65]; // SHA-256 hex; empty means unread.
	uint64_t persistence_revision;

	struct acct_entry *next;
};

struct acct_list_entry
{ // List of loaded accounts
	struct acct_entry *account;
	struct acct_list_entry *next;
};

int is_valid_email(const char *email);
bool is_email_taken(const char *email);

account_racewar_admission account_check_racewar_admission(struct descriptor_data *d, int racewar,
							  bool blocked, bool immortal);
bool account_commit_character_admission(struct descriptor_data *d, struct char_data *character,
					bool blocked, account_racewar_admission *result);
bool save_account_character_departure(struct char_data *character);
void account_format_racewar_denial(const account_racewar_admission *result, char *buffer,
				   size_t buffer_size);

/* Login account-name prompt, preceded by the enabled-mode banner (login_mode_banner.h). */
void send_account_name_prompt(struct descriptor_data *d);
/* Login password prompt (enabled/disabled recovery variant); sets CON_GET_ACCT_PASSWD. */
void send_account_password_prompt(struct descriptor_data *d);
/* True while a login check is pending, including the pulse that completes it. */
bool account_login_password_pulse(struct descriptor_data *d);
/* Close every session on acct_name except one, sending notice (may be NULL) first. */
void close_account_sessions_named(const char *acct_name, struct descriptor_data *except,
				  const char *notice);
/* Borrows fresh for the call; checks its fence and fingerprint, then applies the
 * password durably before publishing it and disconnecting other sessions. */
using account_recovery_apply_done =
	std::function<void(struct descriptor_data *, account_recovery_apply_outcome)>;
void account_apply_recovered_password(
	struct acct_entry *fresh, const char *bcrypt_hash,
	const unsigned char expected_fingerprint[ACCOUNT_RECOVERY_FINGERPRINT_LEN],
	struct descriptor_data *keep_session, account_recovery_apply_done done);
// Create a fresh account without overwriting an existing name. Acknowledgment
// follows durable storage, and the callback only runs for a live session.
void account_create(struct descriptor_data *d,
		    std::function<void(struct descriptor_data *, bool)> done);
void account_apply_verified_email(
	struct acct_entry *fresh, const char *email,
	const unsigned char expected_fingerprint[ACCOUNT_RECOVERY_FINGERPRINT_LEN],
	struct descriptor_data *keep_session, account_recovery_apply_done done);
/* Reads the named account on the writer, behind the saves queued before it, while d
 * waits with its input held. done runs while d is still
 * connected, with the account, which it then owns, or null when there is none; ok is
 * false when the read failed. */
using account_read_done =
	std::function<void(struct descriptor_data *d, bool ok, struct acct_entry *account)>;
void account_read(struct descriptor_data *d, const char *name, account_read_done done);
// A sideswap fences account reads until its final transaction commits.
bool account_sideswap_in_progress(const char *name);
// A session that waits for the writer: its input is held until writer_replied() finds it
// by the id wait_for_writer() gave, or finds nothing once the connection has closed.
uint64_t wait_for_writer(struct descriptor_data *d);
struct descriptor_data *writer_replied(uint64_t id);

struct player_save_completion;
bool account_character_body_held(int pid, struct descriptor_data *except);
bool keep_new_character(struct descriptor_data *d);
void continue_kept_character(struct descriptor_data *d, bool created = false);
bool approve_kept_character(struct descriptor_data *d);
bool decline_kept_character(struct descriptor_data *d, const char *reason);
void account_creation_saved(const player_save_completion &completion);
void account_creation_pulse();
bool account_creation_pending(int pid);
bool account_creation_owner_pending(const char *name);
// Value projection: name/next remain null until publication into an account list.
struct acct_chars account_kept_character_projection(struct char_data *character);
bool account_publish_kept_character(struct acct_entry *account, const struct acct_chars &projection,
				    const char *name);

#endif // DURIS_ACCOUNT_H
