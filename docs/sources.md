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

The collector uses the approved IP address while TLS and HTTP retain the URL's host name. HTTP credentials, query strings, and redirects are excluded. HTTP checks default to 15 seconds and open and resolve incidents after two consecutive observations. Authorization failures produce an unknown state. The snapshot reports `metrics.last_success_at` in UTC only after a response matched the configured status. A later mismatch, timeout or authorization failure preserves that timestamp. Restarting the process or changing that source's configuration clears it until the next match. Saving identical settings or editing another source preserves the observation and the check schedule. A saved HTTP source keeps its ID and counts toward the 32-source limit while its address is paused.

Editing a paused source to use an approved address resumes its open incident with the original ID and opening time. Recovery still requires two consecutive successful checks. If the dashboard confirms a change but cannot refresh the list, reload the page before acting on that list again.

Deleting an HTTP source closes its active incident in the same SQLite transaction. The history API returns the closing time in `resolved_at` and the reason in `resolution_reason` (`source_removed` or `recovered`). Both fields are null while the incident is open. Reusing the source ID starts a new monitoring period. Earlier recovery records keep their meaning after an upgrade.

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
