output "instance_id" {
  value = aws_instance.host.id
}

output "instance_public_ip" {
  value       = aws_instance.host.public_ip
  description = "Outbound address only; the security group accepts inbound traffic from the ALB."
}

output "root_volume_id" {
  value       = aws_instance.host.root_block_device[0].volume_id
  description = "Encrypted persistent EBS root volume; retain a snapshot before replacing the host."
}

output "application_url" {
  value = local.public_origin
}

output "load_balancer_dns_name" {
  value = aws_lb.arrakis.dns_name
}

output "runtime_secret_arn" {
  value = aws_secretsmanager_secret.runtime.arn
}

output "github_deploy_role_arn" {
  value = aws_iam_role.github_deploy.arn
}

output "ecr_registry" {
  value = local.account_registry
}

output "backend_image_repository" {
  value = aws_ecr_repository.backend.repository_url
}

output "frontend_image_repository" {
  value = aws_ecr_repository.frontend.repository_url
}
