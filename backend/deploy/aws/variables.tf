variable "aws_region" {
  description = "AWS region for the single-node research deployment."
  type        = string
  default     = "us-east-1"
}

variable "availability_zone_ids" {
  description = "Two availability zone IDs in aws_region. Defaults to two us-east-1 zones; override for another region."
  type        = list(string)
  default     = ["use1-az1", "use1-az2"]

  validation {
    condition     = length(var.availability_zone_ids) == 2 && length(distinct(var.availability_zone_ids)) == 2
    error_message = "Provide exactly two distinct Availability Zone IDs in the selected AWS region."
  }
}

variable "ubuntu_ami_id" {
  description = "Canonical Ubuntu 24.04 LTS amd64 AMI ID for aws_region; resolve from Canonical's public SSM parameter before planning."
  type        = string

  validation {
    condition     = can(regex("^ami-[0-9a-f]{8,17}$", var.ubuntu_ami_id))
    error_message = "ubuntu_ami_id must be a region-local EC2 AMI ID such as ami-0123456789abcdef0."
  }
}

variable "environment" {
  type    = string
  default = "research"
}

variable "github_repository" {
  description = "GitHub owner/repository allowed to publish and deploy images."
  type        = string
  default     = "SuperNova-W/Arrakis"
}

variable "github_branch" {
  description = "Only this GitHub branch may assume the deployment role."
  type        = string
  default     = "master"
}

variable "instance_type" {
  description = "EC2 host for the Compose stack; choose enough memory for FinBERT, Kafka, and PostgreSQL."
  type        = string
  default     = "t3.large"
}

variable "root_volume_size_gib" {
  type    = number
  default = 100

  validation {
    condition     = var.root_volume_size_gib >= 50
    error_message = "The encrypted host volume must be at least 50 GiB for images, Kafka, and PostgreSQL data."
  }
}

variable "certificate_arn" {
  description = "Optional ACM certificate ARN. When set, HTTP redirects to HTTPS."
  type        = string
  default     = ""
}

variable "public_origin" {
  description = "Optional exact browser origin, including scheme and host. Defaults to the ALB origin."
  type        = string
  default     = ""
}

variable "vpc_cidr" {
  type    = string
  default = "10.40.0.0/16"
}

variable "secret_name" {
  description = "Secrets Manager name. Populate the secret value after Terraform creates it."
  type        = string
  default     = "arrakis/runtime"
}

variable "backend_repository_name" {
  type    = string
  default = "arrakis/backend"
}

variable "frontend_repository_name" {
  type    = string
  default = "arrakis/frontend"
}
