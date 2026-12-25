# AWS single-host research deployment

This Terraform stack provisions a small AWS research environment that runs the existing Docker
Compose topology on one encrypted EC2 host. Kafka and PostgreSQL stay in the Compose network, so
this is a reproducible portfolio deployment and recovery target, not a highly available production
cluster. The public ALB is the only inbound route; host ports for Kafka, PostgreSQL, Grafana, and the
market API are not open in its security group. The instance has no SSH ingress and uses Systems
Manager for deployment commands.

The ALB serves the UI and forwards the same origin to the Compose Nginx proxy. Set an ACM certificate
ARN for HTTPS. Without a certificate, the stack is HTTP-only and should be used for review, not for
collecting provider credentials. The runtime secret is read from AWS Secrets Manager by the host
instance role. Terraform never receives its value.

## Prerequisites

- Terraform 1.6 or later and an AWS CLI profile with rights to create VPC, EC2, ALB, ECR, IAM,
  Secrets Manager, and CloudWatch resources.
- A Canonical Ubuntu 24.04 LTS amd64 AMI ID and two Availability Zone IDs for the selected region.
  Look up the current AMI through Canonical's public SSM parameter (the caller needs
  `ssm:GetParameter`) and look up AZ IDs in the AWS console or with `ec2:DescribeAvailabilityZones`.
- The AWS account must not already contain the GitHub Actions OIDC provider, or the existing
  `token.actions.githubusercontent.com` provider must be imported into this Terraform state.
- A public GitHub repository or repository access available from the EC2 host.
- The exact FinBERT ONNX, pooled-embedding ONNX, and vocabulary files at operator-controlled HTTPS
  or S3-compatible URLs. Their SHA-256 checks are pinned in `models/finbert/manifest.json`.
- GitHub repository secrets for the three FinBERT artifact URLs and the frontend provider keys.

## Provision

From this directory, initialize and review the plan before creating AWS resources:

```sh
terraform init
cp terraform.tfvars.example terraform.tfvars
terraform plan -var-file=terraform.tfvars -out=arrakis.tfplan
terraform apply arrakis.tfplan
```

If the account already has the GitHub OIDC provider, import it before planning:

```sh
terraform import aws_iam_openid_connect_provider.github \
  "arn:aws:iam::$(aws sts get-caller-identity --query Account --output text):oidc-provider/token.actions.githubusercontent.com"
```

For HTTPS, pass `-var='certificate_arn=arn:aws:acm:...'` and optionally
`-var='public_origin=https://research.example.com'`. Point that DNS name at the ALB after
provisioning. The certificate must cover the chosen origin and be in the ALB's region.
Canonical documents the Ubuntu AMI lookup at
[Find Ubuntu images on AWS](https://ubuntu.com/aws/docs/aws-how-to/instances/find-ubuntu-images/);
for this stack, use `/aws/service/canonical/ubuntu/server/24.04/stable/current/amd64/hvm/ebs-gp3/ami-id`.
Alternatively, Canonical's public [EC2 release locator](https://cloud-images.ubuntu.com/locator/ec2/releasesTable)
lists region-specific image IDs; refresh `ubuntu_ami_id` in the private tfvars file before applying.
The checked-in example pins the us-east-1 Ubuntu 24.04 image published on 2026-11-07 so the example
plan is reproducible.
The default instance type is `t3.large`; `root_volume_size_gib` defaults to 100 GiB. Review AWS
pricing for the selected region before applying; these resources can incur ongoing charges. With
the current defaults and no account credits, the always-on baseline is approximately $96/month
before variable usage and other account-specific charges. See the itemized assumptions in
[`backend/docs/deployment-plan.md`](../../docs/deployment-plan.md) and confirm them in the AWS
Pricing Calculator before applying.

Terraform creates an empty Secrets Manager secret. Populate it with a JSON object before the first
deployment. At minimum it must contain `POSTGRES_PASSWORD` (at least 16 characters) and
`FINNHUB_API_KEY`. Optional keys include `NEWS_POLL_INTERVAL_SECONDS`, `NEWS_POLL_LOOKBACK_DAYS`,
`ARRAKIS_NEWS_MODEL_ENABLED`, `ARRAKIS_MARKET_MODEL_ENABLED`, `SUPABASE_URL`,
`SUPABASE_ANON_KEY`, `TWELVE_DATA_API_KEY`, and `GRAFANA_ADMIN_PASSWORD`.

```sh
aws secretsmanager put-secret-value \
  --secret-id "$(terraform output -raw runtime_secret_arn)" \
  --secret-string file://runtime-secrets.json
```

Keep `runtime-secrets.json` out of Git. The secret should use a unique deployment password; the
Compose-only development fallback must never be used here.

## Build and deploy

Run the manual **AWS deploy** workflow from the configured branch. It downloads and checks the exact
FinBERT artifacts, verifies all sector model checksums and feature manifests, builds immutable
backend and frontend images tagged with the commit SHA and run number, publishes them to ECR, then
uses GitHub OIDC and SSM Run Command to deploy them. The workflow requires the following repository
secrets:

- `ARRAKIS_FINBERT_MODEL_URL`
- `ARRAKIS_FINBERT_VOCAB_URL`
- `ARRAKIS_FINBERT_POOLED_MODEL_URL`
- `VITE_FINNHUB_API_KEY`
- `VITE_TWELVE_DATA_API_KEY`
- optionally `VITE_SUPABASE_URL` and `VITE_SUPABASE_ANON_KEY`

Pass the `github_deploy_role_arn`, `instance_id`, and `aws_region` Terraform outputs to the workflow.
The job polls the SSM command and fails unless the API `/health` route and frontend root both return
success. On an application health-check failure, the host re-pulls and restores the prior image tag
and source commit. This is a single-host rollback; database schema rollbacks remain an operator
procedure.

The GitHub role trust policy is limited to the configured repository and branch, as recommended in
[AWS IAM's GitHub OIDC guidance](https://docs.aws.amazon.com/IAM/latest/UserGuide/id_roles_create_for-idp_oidc.html).
It receives short-lived credentials through GitHub's OIDC identity provider; no AWS access key is
stored in GitHub.

## Operations and limits

- Use Systems Manager Session Manager or Run Command; no inbound SSH rule is created.
- The `awslogs` Compose overlay writes each container's output to the Terraform-created CloudWatch
  log group with 30-day retention. The Prometheus and Grafana ports remain private; use SSM port
  forwarding for an operator session.
- `docker compose --project-directory /opt/arrakis/backend ps` and the Arrakis runbook are the first
  checks after a deployment.
- PostgreSQL and Kafka use Compose volumes on the encrypted EC2 root volume. The volume is retained
  on instance termination, but this design has no automatic cross-AZ recovery. Snapshot and restore
  the volume before replacing the host.
- The system remains research-only. No AWS service can place trades, and model candidates continue to
  report their experimental status until an independent promotion gate passes.
- This deployment does not prove AWS recovery, scaling, or availability until applied and exercised
  in an AWS account. The repository workflow only creates an executable deployment path.
