/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

/* A source of pre-authenticated tokens (oVirt, VMware Horizon) */
#define SHELL_TYPE_CREDENTIAL_MANAGER (shell_credential_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellCredentialManager, shell_credential_manager,
                      SHELL, CREDENTIAL_MANAGER, GObject)

ShellCredentialManager *shell_credential_manager_get_ovirt   (void);
ShellCredentialManager *shell_credential_manager_get_vmware  (void);
const char             *shell_credential_manager_get_service (ShellCredentialManager *self);
const char             *shell_credential_manager_get_token   (ShellCredentialManager *self);
void                    shell_credential_manager_set_token   (ShellCredentialManager *self,
                                                              const char             *token);

#define SHELL_OVIRT_SERVICE_NAME "gdm-ovirtcred"
#define SHELL_VMWARE_SERVICE_NAME "gdm-vmwcred"

/* Smartcard tokens, as seen by the settings daemon */
#define SHELL_TYPE_SMARTCARD_MANAGER (shell_smartcard_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellSmartcardManager, shell_smartcard_manager,
                      SHELL, SMARTCARD_MANAGER, GObject)

ShellSmartcardManager *shell_smartcard_manager_get_default            (void);
gboolean               shell_smartcard_manager_has_inserted_tokens      (ShellSmartcardManager *self);
gboolean               shell_smartcard_manager_has_inserted_login_token (ShellSmartcardManager *self);
gboolean               shell_smartcard_token_get_used_to_login          (GDBusProxy *token);

/* Fingerprint readers (fprintd) */
typedef enum
{
  SHELL_FINGERPRINT_READER_NONE,
  SHELL_FINGERPRINT_READER_PRESS,
  SHELL_FINGERPRINT_READER_SWIPE,
} ShellFingerprintReaderType;

#define SHELL_TYPE_FINGERPRINT_MANAGER (shell_fingerprint_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellFingerprintManager, shell_fingerprint_manager,
                      SHELL, FINGERPRINT_MANAGER, GObject)

ShellFingerprintManager   *shell_fingerprint_manager_get_default      (void);
ShellFingerprintReaderType shell_fingerprint_manager_get_reader_type  (ShellFingerprintManager *self);
gboolean                   shell_fingerprint_manager_get_reader_found (ShellFingerprintManager *self);
void                       shell_fingerprint_manager_check_reader_type (ShellFingerprintManager *self,
                                                                        GCancellable            *cancellable);

/* FIDO2 security keys */
#define SHELL_TYPE_FIDO2_TOKEN_MANAGER (shell_fido2_token_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellFido2TokenManager, shell_fido2_token_manager,
                      SHELL, FIDO2_TOKEN_MANAGER, GObject)

ShellFido2TokenManager *shell_fido2_token_manager_get_default       (void);
gboolean                shell_fido2_token_manager_has_inserted_tokens (ShellFido2TokenManager *self);

/* Network realms (realmd), for the login hint */
#define SHELL_TYPE_REALM_MANAGER (shell_realm_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellRealmManager, shell_realm_manager,
                      SHELL, REALM_MANAGER, GObject)

ShellRealmManager *shell_realm_manager_new              (void);
const char        *shell_realm_manager_get_login_format (ShellRealmManager *self);
void               shell_realm_manager_release          (ShellRealmManager *self);

G_END_DECLS
