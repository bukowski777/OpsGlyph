# LIVE sources and display pairing

The local dashboard starts in DEMO with deterministic fixtures. LIVE starts only when the operator chooses that profile. An empty LIVE profile displays **Not configured**.

## Local Rust service

Save a bootstrap JSON file in a private application directory. For a test with an endpoint you operate on loopback:

```json
{
  "approved_http_addresses": ["127.0.0.1:8080"],
  "host": {"id": "local-host", "name": "Development host", "mount": "/"}
}
```

```sh
./scripts/dev live /path/to/sources.json 8099
```

Open the loopback dashboard, choose **Sources**, and add the endpoint URL, the approved socket, the expected status, timeout and check interval. The timeout accepts 1–30 seconds and defaults to 3 seconds for bootstrap JSON, API callers and existing SQLite rows. **Test** runs one explicitly requested check against the same approved socket with the saved timeout and returns its outcome. Save the source to begin periodic collection. The optional bootstrap `http` list seeds a new LIVE database. Saved sources subsequently live in SQLite. An address removed from the bootstrap list stops collecting when the service restarts and stays available for edit or removal in the source list.

The collector uses the approved IP address while TLS and HTTP retain the URL's host name. HTTP credentials, query strings, and redirects are excluded. HTTP checks default to 15 seconds. Two consecutive failures open an incident and two consecutive successes resolve it. The snapshot reports `metrics.last_success_at` in UTC only after a scheduled check passes all configured conditions. A later mismatch, timeout or authorization failure preserves that timestamp. Restarting the process or changing that source's configuration clears it until the next match. Saving identical settings or editing another source preserves the observation and the check schedule. A saved HTTP source keeps its ID and counts toward the 32-source limit while its address is paused.

Editing a paused source to use an approved address resumes its open incident with the original ID and opening time. Recovery still requires two consecutive successful checks. If the dashboard confirms a change but cannot refresh the list, reload the page before acting on that list again.

Deleting an HTTP source closes its active incident in the same SQLite transaction. The history API returns the closing time in `resolved_at` and the reason in `resolution_reason` (`source_removed` or `recovered`). Both fields are null while the incident is open. Reusing the source ID starts a new monitoring period. Earlier recovery records keep their meaning after an upgrade.

### Check a JSON field

In **Sources**, edit a LIVE source. Under **Response check**, choose **HTTP status + JSON text** or **HTTP status + JSON boolean**. Enter the field and the expected value, save, then use **Test**. A manual test uses the saved rule and leaves incident counters, observations and the schedule unchanged. Select **HTTP status only** to disable the check.

For example, use the following source in the bootstrap `http` array or the admin API.

```json
{
  "id": "demo-api",
  "name": "DEMO API",
  "url": "http://127.0.0.1:8080/health",
  "approved_address": "127.0.0.1:8080",
  "expected_status": 200,
  "json_check": {"field": "status", "equals": "healthy"}
}
```

Use `{"field":"ready","equals":false}` as the value of `json_check` for a boolean. The field is a literal top-level key, up to 64 UTF-8 bytes with at least one non-whitespace character. Text values are case-sensitive and use 1–128 UTF-8 bytes. Neither input accepts control characters. The admin API returns the saved rule, so use only non-sensitive values.

The encoded source definition must fit in 2 KiB for POST and PATCH. A PATCH replaces the definition. Include the rule to keep it. Omitting it restores status-only behavior.

| Response | Check result |
|---|---|
| Expected HTTP status and exact match | Success. Latency includes the body check. |
| Expected status and same type with a different value, such as `"unhealthy"` | Failure. Infra shows **Content mismatch**. |
| Missing or duplicate key, wrong type, invalid or incomplete JSON, or more than 8 KiB | Unknown. Infra shows **JSON unavailable**. |
| 401, 403 or 429 | Unknown. Other unexpected statuses fail before the body is read. |

Unknown breaks the run of consecutive results and preserves any open incident. The existing timeout covers the whole request. An incomplete body after matching headers, including a read timeout, gives Unknown. Status-only checks skip the body.

### Fast confirmation

In **Sources**, edit a LIVE HTTP source, select **Fast confirmation** and save. This works with status-only checks and JSON rules. The option is off by default, including for existing SQLite rows. For bootstrap and admin API requests, set `"fast_confirmation": true` on the source. A full PATCH with the field omitted or set to `false` disables the option. The API omits it when disabled.

After the first definitive failure outside an incident, the worker waits five seconds or the usual interval, whichever is shorter. This advances one scheduled check. The wait starts after publication and a busy collector can delay the request. With the default 15-second interval, the next check starts about 10 seconds earlier. The first failure still appears at the usual time.

Two consecutive failures are still required. A success or an unknown result breaks the failure streak. **Test** leaves it unchanged. Open incidents and recovery keep the ordinary cadence. Repeated isolated failures can increase request volume because each new streak can advance one check.

### Recent HTTP checks

In **Projects → Infra**, the HTTP row shows up to 24 scheduled checks for the named source. Read from left to right. A tall green bar means success, a short red bar means failure and a purple dot means unknown. Thin grey lines on the left are empty slots. The text below gives the counts and the age of the latest attempt. Each occupied slot represents one check, even when the interval changes.

The first success during an incident appears immediately. The incident closes on the second consecutive success. When the reading expires or the terminal goes offline, the strip dims and current health becomes unknown. The terminal keeps aging the last check while it can track elapsed time. The separate latency graph still contains successful checks only.

The server keeps each source's history in memory. **Test** leaves it unchanged. Editing the source settings, deleting and recreating the source or restarting the server starts a new series. Until a result arrives, or when using a server without this detail, Infra displays the usual HTTP row.

### GitHub Actions

An optional `github` array takes records with `id`, `name`, `owner`, `repository`, `branch` and `token_file`. Set `workflow` to a YAML filename such as `"build.yml"` or a positive workflow ID written as a string to select one workflow. Without that field, the collector keeps reporting the latest run for the branch across the repository. Create a fine-grained GitHub token with **Actions: read** for the selected repository. Put the token on the server in a file readable only by the service account, mode `0600`. Use the absolute file path in JSON. [GitHub workflow runs API](https://docs.github.com/en/rest/actions/workflow-runs#list-workflow-runs-for-a-workflow)

Delivery shows the configured source name, workflow outcome, update time in UTC on the terminal, and branch and duration when available. The web dashboard can link to the run. An empty successful lookup reports no run. A rate limit has its own status and follows GitHub's retry or reset window. A permission or transport problem shows GitHub unavailable. An earlier run can stay visible as history. [GitHub rate limits](https://docs.github.com/en/rest/using-the-rest-api/rate-limits-for-the-rest-api#exceeding-the-rate-limit)

## Home Assistant

In the OpsGlyph app's **Configuration** tab, choose `live` and enter any approved sockets under `approved_http_addresses`. Enable `host_metrics` to sample the resources visible to the app container and its `/data` mount. Restart OpsGlyph, open **Open Web UI**, then select **Sources**. Home Assistant administrators control both the approved destinations and the sources. [Home Assistant app options](https://contributors.home-assistant.io/apps/guides/options/)

To enable **Delivery**, provision a fine-grained GitHub token with **Actions: read** for the selected repository. For a local installation, install it at `/app_configs/local_opsglyph_demo/github-actions.token`, owned by `10001:10001` with mode `0600`. OpsGlyph reads the file at `/config/github-actions.token` through a read-only mount of its dedicated configuration directory. Provision the file before enabling collection. In **Configuration**, set `github_repository` to `OWNER/REPOSITORY`, `github_branch` to the branch to watch and `github_workflow` to its workflow filename or ID. The branch defaults to `main`. An empty workflow selects the latest run for the branch. Restart the app to apply the options or rotate the token. Clear `github_repository` and restart to disable GitHub collection.

## Display pairing and layout

An authorized installation can set `OPSGLYPH_DEVICE_AUTH=1` on a device listener with a verified certificate and an explicit private address. For loopback-only development:

```sh
OPSGLYPH_DEVICE_AUTH=1 ./scripts/dev dashboard
```

In **Devices**, pair the display and save its ID and the token shown once. Use the USB [provisioning tool](hardware.md#ordered-checks) with the CA, device HTTPS URL and credentials for the approved test network. Revoke a device from the same **Devices** pane. Revocation applies before conditional snapshot responses.

In **Configure**, choose and arrange the Home blocks. The editor preview is an HTML mockup. A compatible terminal receives the order in its next changed HTTPS snapshot, then keeps that order through a temporary disconnect. An OpsGlyph restart retains the layout in SQLite. The [Home Assistant guide](home-assistant.md#authorize-one-lan-terminal) explains how to enable paired LAN access.
