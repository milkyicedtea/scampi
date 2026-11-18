//! XPipe RDP entries onto Scampi RDP connections.
//!
//! `rdpSimple` (direct, also created by XPipe's ".rdp file" import):
//! `associatedHost`, `host`, `port`, `domain`, `gateway`, `additionalOptions`,
//! `identity`. `rdpTunnel` (RDP over SSH to the same machine): `tunnelHost`,
//! `port`, `additionalOptions`, `identity`, falling back to the SSH host's
//! identity like XPipe does.

use std::path::Path;

use serde_json::Value;

use crate::{
    Identity, LOCAL_MACHINE, RdpClient, Reader, XpipeConnection, append_description, host_of, mark,
};

const RDP_PORT: i64 = 3389;

impl Reader {
    pub(crate) fn rdp_simple(
        &self,
        dir: &Path,
        entry: &Value,
        store: &Value,
    ) -> Option<XpipeConnection> {
        let mut connection = self.base(dir, entry, "rdp")?;
        let associated = store["associatedHost"]
            .as_str()
            .and_then(|id| self.store(id).map(|host| (id, host)));
        connection.input.host = associated
            .as_ref()
            .and_then(|(_, host)| host_of(host))
            .or_else(|| host_of(store))?;
        connection.input.port = store["port"].as_i64().unwrap_or(RDP_PORT);

        self.apply_identity(&mut connection, self.identity(&store["identity"]));
        if let Some(domain) = non_empty(&store["domain"]) {
            connection.input.domain = Some(domain);
        }

        let tunnel_gateway = associated.as_ref().and_then(|(_, host)| {
            host["gateway"]
                .as_str()
                .filter(|id| *id != LOCAL_MACHINE)
                .map(str::to_owned)
        });
        match (
            store["gateway"].as_str().filter(|id| *id != LOCAL_MACHINE),
            tunnel_gateway,
        ) {
            (Some(gateway), _) => {
                let name = self.entry_name(gateway);
                match self
                    .store(gateway)
                    .as_ref()
                    .and_then(|g| g["type"].as_str())
                {
                    Some("rdpGateway") => mark(
                        &mut connection,
                        "host",
                        &format!("XPipe usava il gateway RD «{name}», non supportato da Scampi"),
                    ),
                    _ => mark_tunnel(&mut connection, &name),
                }
            }
            (None, Some(gateway)) => mark_tunnel(&mut connection, &self.entry_name(&gateway)),
            (None, None) => {}
        }

        self.finish(&mut connection, store);
        Some(connection)
    }

    pub(crate) fn rdp_tunnel(
        &self,
        dir: &Path,
        entry: &Value,
        store: &Value,
    ) -> Option<XpipeConnection> {
        let mut connection = self.base(dir, entry, "rdp")?;
        let tunnel = store["tunnelHost"].as_str()?;
        let tunnel_store = self.store(tunnel)?;
        connection.input.host = host_of(&tunnel_store)?;
        connection.input.port = store["port"].as_i64().unwrap_or(RDP_PORT);

        let mut identity = self.identity(&store["identity"]);
        let needs_user = identity.username.is_none();
        let needs_password = identity.password.is_none() && identity.password_issue.is_none();
        if needs_user || needs_password {
            let ssh = self.identity(&tunnel_store["identity"]);
            if needs_user {
                identity.username = ssh.username;
            }
            if needs_password {
                identity.password = ssh.password;
                identity.password_issue = ssh.password_issue;
            }
        }
        self.apply_identity(&mut connection, identity);

        let reason = format!(
            "XPipe apriva RDP in un tunnel SSH via «{}»: Scampi si collega \
             direttamente a {}:{}, che potrebbe non essere raggiungibile",
            self.entry_name(tunnel),
            connection.input.host,
            connection.input.port
        );
        mark(&mut connection, "jump_host_id", &reason);

        self.finish(&mut connection, store);
        Some(connection)
    }

    /// Username (with `DOMAIN\user` split like XPipe's launch config) and password.
    fn apply_identity(&self, connection: &mut XpipeConnection, identity: Identity) {
        if let Some(username) = identity.username {
            match username.split_once('\\') {
                Some((domain, user)) if !domain.is_empty() && !user.is_empty() => {
                    connection.input.domain = Some(domain.to_owned());
                    connection.input.username = user.to_owned();
                }
                _ => connection.input.username = username,
            }
        }
        connection.password = identity.password;
        if let Some(issue) = identity.password_issue {
            mark(
                connection,
                "password",
                &format!("password non importata: {issue}"),
            );
        }
    }

    /// `.rdp` options, then the marks that depend on XPipe's RDP client.
    fn finish(&self, connection: &mut XpipeConnection, store: &Value) {
        let explicit_security = store["additionalOptions"]
            .as_str()
            .is_some_and(|options| apply_options(connection, options));
        if !explicit_security {
            // Remmina and mstsc both negotiate when the .rdp file says nothing.
            connection.input.rdp_security = "any".to_owned();
        }
        if self.rdp_client != RdpClient::Mstsc {
            return;
        }
        if !explicit_security {
            mark(
                connection,
                "rdp_security",
                "XPipe usava mstsc, che negozia la sicurezza da solo: impostato «Auto», \
                 scegli NLA o TLS se la connessione fallisce",
            );
        }
        let password_marked = connection
            .review_marks
            .iter()
            .any(|review| review.field == "password");
        if connection.password.is_none() && !password_marked {
            mark(
                connection,
                "password",
                "XPipe avviava mstsc: la password poteva essere salvata solo nelle \
                 credenziali di Windows (TERMSRV), che non si possono esportare. \
                 Verrà chiesta al primo avvio",
            );
        }
    }
}

/// Apply `name:type:value` .rdp lines; the rest goes to the description.
/// Returns whether the options set the security layer.
fn apply_options(connection: &mut XpipeConnection, options: &str) -> bool {
    let input = &mut connection.input;
    let mut unmapped = Vec::new();
    let (mut credssp_off, mut negotiate_off) = (false, false);
    for line in options
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty())
    {
        let mut parts = line.splitn(3, ':');
        let (Some(name), Some(_), Some(value)) = (parts.next(), parts.next(), parts.next()) else {
            unmapped.push(line);
            continue;
        };
        let name = name.trim().to_ascii_lowercase();
        let value = value.trim();
        let number = value.parse::<i64>().ok();
        let applied = match (name.as_str(), number) {
            ("desktopwidth", Some(width)) => {
                input.rdp_width = Some(width);
                true
            }
            ("desktopheight", Some(height)) => {
                input.rdp_height = Some(height);
                true
            }
            ("screen mode id", Some(mode)) => {
                input.rdp_fullscreen = mode == 2;
                true
            }
            ("authentication level", Some(level)) => {
                input.rdp_cert_ignore = level == 0;
                true
            }
            ("enablecredsspsupport", Some(enabled)) => {
                credssp_off = enabled == 0;
                true
            }
            ("negotiate security layer", Some(enabled)) => {
                negotiate_off = enabled == 0;
                true
            }
            ("connection type", Some(kind)) => {
                input.rdp_network = match kind {
                    1 => "modem",
                    2..=5 => "wan",
                    6 => "lan",
                    _ => "auto",
                }
                .to_owned();
                true
            }
            ("server port", Some(port)) if (1..=65_535).contains(&port) => {
                input.port = port;
                true
            }
            ("domain", _) if !value.is_empty() => {
                input.domain = Some(value.to_owned());
                true
            }
            ("username", _) if !value.is_empty() && input.username.is_empty() => {
                input.username = value.to_owned();
                true
            }
            _ => false,
        };
        if !applied {
            unmapped.push(line);
        }
    }
    let explicit_security = negotiate_off || credssp_off;
    if negotiate_off {
        input.rdp_security = "rdp".to_owned();
    } else if credssp_off {
        input.rdp_security = "tls".to_owned();
    }
    if !unmapped.is_empty() {
        let text = format!(
            "Opzioni RDP di XPipe non applicate:\n{}",
            unmapped.join("\n")
        );
        append_description(connection, &text);
        mark(
            connection,
            "description",
            "opzioni .rdp aggiuntive di XPipe non supportate (copiate nella descrizione)",
        );
    }
    explicit_security
}

fn mark_tunnel(connection: &mut XpipeConnection, through: &str) {
    mark(
        connection,
        "jump_host_id",
        &format!(
            "XPipe instradava RDP attraverso «{through}»: Scampi non tunnela RDP, \
             apri un tunnel SSH e punta l'host a localhost"
        ),
    );
}

fn non_empty(value: &Value) -> Option<String> {
    value
        .as_str()
        .map(str::trim)
        .filter(|text| !text.is_empty())
        .map(str::to_owned)
}
